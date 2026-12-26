#include "drivers/usb/usb.h"

#include "arch/spinlock.h"
#include "drivers/blk.h"
#include "drivers/pit.h"
#include "fs/vfs.h"
#include "lib/kprintf.h"
#include "lib/string.h"

#define USB_MAX_MSC     4
#define CBW_SIGNATURE   0x43425355u
#define CSW_SIGNATURE   0x53425355u
#define MSC_MAX_SECTORS 32u

struct bot_cbw {
    uint32_t dCBWSignature;
    uint32_t dCBWTag;
    uint32_t dCBWDataTransferLength;
    uint8_t  bmCBWFlags;
    uint8_t  bCBWLUN;
    uint8_t  bCBWCBLength;
    uint8_t  CBWCB[16];
} __attribute__((packed));

struct bot_csw {
    uint32_t dCSWSignature;
    uint32_t dCSWTag;
    uint32_t dCSWDataResidue;
    uint8_t  bCSWStatus;
} __attribute__((packed));

struct usb_msc_dev {
    bool               used;
    struct usb_device *dev;
    uint8_t            ep_in_addr;
    uint8_t            ep_in_dci;
    uint8_t            ep_out_addr;
    uint8_t            ep_out_dci;
    uint32_t           next_tag;
    uint64_t           sectors;
    uint32_t           block_size;
    char               model[44];
    int                blk_idx;
};

static struct usb_msc_dev g_mscs[USB_MAX_MSC];
static spinlock_t g_msc_lock = SPINLOCK_INIT;

static void msc_clear_halt(struct usb_msc_dev *m, uint8_t ep_addr, uint8_t dci) {
    struct xhci_usb_setup setup;
    setup.bmRequestType = 0x02u; /* Host-to-device, Standard, Endpoint */
    setup.bRequest      = USB_REQ_CLEAR_FEATURE;
    setup.wValue        = 0u;    /* ENDPOINT_HALT */
    setup.wIndex        = ep_addr;
    setup.wLength       = 0;
    (void)xhci_control_transfer(m->dev->hc, m->dev->slot_id, &setup, NULL, 0, false, 300u);
    (void)xhci_reset_endpoint(m->dev->hc, m->dev->slot_id, dci);
}

static bool msc_bot_cmd(struct usb_msc_dev *m, const uint8_t *cdb, uint8_t cdb_len,
                        void *data, uint32_t data_len, bool dir_in, uint8_t *out_status) {
    if (!m || !m->used || !m->dev || !m->dev->active) return false;

    uint32_t tag = m->next_tag++;
    struct bot_cbw cbw;
    memset(&cbw, 0, sizeof(cbw));
    cbw.dCBWSignature          = CBW_SIGNATURE;
    cbw.dCBWTag                = tag;
    cbw.dCBWDataTransferLength = data_len;
    cbw.bmCBWFlags             = dir_in ? 0x80u : 0x00u;
    cbw.bCBWLUN                = 0;
    cbw.bCBWCBLength           = cdb_len;
    memcpy(cbw.CBWCB, cdb, cdb_len);

    uint32_t actual = 0, cc = 0;
    if (!xhci_bulk_transfer(m->dev->hc, m->dev->slot_id, m->ep_out_dci,
                            &cbw, sizeof(cbw), false, 1500u, &actual, &cc)) {
        if (cc == XHCI_CC_STALL) {
            msc_clear_halt(m, m->ep_out_addr, m->ep_out_dci);
        }
        return false;
    }

    if (data_len > 0) {
        uint8_t dci  = dir_in ? m->ep_in_dci : m->ep_out_dci;
        uint8_t addr = dir_in ? m->ep_in_addr : m->ep_out_addr;
        if (!xhci_bulk_transfer(m->dev->hc, m->dev->slot_id, dci,
                                data, data_len, dir_in, 3000u, &actual, &cc)) {
            if (cc == XHCI_CC_STALL) {
                msc_clear_halt(m, addr, dci);
            } else if (cc != XHCI_CC_SHORT_PACKET) {
                return false;
            }
        }
    }

    struct bot_csw csw;
    memset(&csw, 0, sizeof(csw));
    if (!xhci_bulk_transfer(m->dev->hc, m->dev->slot_id, m->ep_in_dci,
                            &csw, sizeof(csw), true, 1500u, &actual, &cc)) {
        if (cc == XHCI_CC_STALL) {
            msc_clear_halt(m, m->ep_in_addr, m->ep_in_dci);
            if (!xhci_bulk_transfer(m->dev->hc, m->dev->slot_id, m->ep_in_dci,
                                    &csw, sizeof(csw), true, 1500u, &actual, &cc)) {
                return false;
            }
        } else {
            return false;
        }
    }

    if (actual < sizeof(csw) || csw.dCSWSignature != CSW_SIGNATURE || csw.dCSWTag != tag) {
        return false;
    }
    if (out_status) *out_status = csw.bCSWStatus;
    return csw.bCSWStatus == 0;
}

static bool msc_request_sense(struct usb_msc_dev *m) {
    uint8_t cdb[6] = { 0x03u, 0, 0, 0, 18u, 0 };
    uint8_t sense[18];
    uint8_t st = 0;
    return msc_bot_cmd(m, cdb, 6, sense, 18u, true, &st);
}

static bool msc_blk_read(void *ctx, uint64_t lba, uint32_t count, void *buf) {
    struct usb_msc_dev *m = (struct usb_msc_dev *)ctx;
    if (!m || !m->used || !buf || count == 0) return false;
    if (lba > 0xFFFFFFFFULL || count > m->sectors - lba) return false;

    uint8_t *dst = (uint8_t *)buf;
    uint32_t rem = count;
    uint32_t cur = (uint32_t)lba;

    uint64_t irq = spin_lock_irqsave(&g_msc_lock);
    while (rem > 0) {
        uint32_t burst = (rem > MSC_MAX_SECTORS) ? MSC_MAX_SECTORS : rem;
        uint8_t cdb[10] = {
            0x28u, 0,
            (uint8_t)(cur >> 24), (uint8_t)(cur >> 16),
            (uint8_t)(cur >> 8),  (uint8_t)(cur & 0xFFu),
            0,
            (uint8_t)(burst >> 8), (uint8_t)(burst & 0xFFu),
            0
        };
        uint8_t st = 0;
        if (!msc_bot_cmd(m, cdb, 10, dst, burst * 512u, true, &st)) {
            (void)msc_request_sense(m);
            spin_unlock_irqrestore(&g_msc_lock, irq);
            return false;
        }
        dst += burst * 512u;
        cur += burst;
        rem -= burst;
    }
    spin_unlock_irqrestore(&g_msc_lock, irq);
    return true;
}

static bool msc_blk_write_noflush(void *ctx, uint64_t lba, uint32_t count, const void *buf) {
    struct usb_msc_dev *m = (struct usb_msc_dev *)ctx;
    if (!m || !m->used || !buf || count == 0) return false;
    if (lba > 0xFFFFFFFFULL || count > m->sectors - lba) return false;

    const uint8_t *src = (const uint8_t *)buf;
    uint32_t rem = count;
    uint32_t cur = (uint32_t)lba;

    uint64_t irq = spin_lock_irqsave(&g_msc_lock);
    while (rem > 0) {
        uint32_t burst = (rem > MSC_MAX_SECTORS) ? MSC_MAX_SECTORS : rem;
        uint8_t cdb[10] = {
            0x2Au, 0,
            (uint8_t)(cur >> 24), (uint8_t)(cur >> 16),
            (uint8_t)(cur >> 8),  (uint8_t)(cur & 0xFFu),
            0,
            (uint8_t)(burst >> 8), (uint8_t)(burst & 0xFFu),
            0
        };
        uint8_t st = 0;
        if (!msc_bot_cmd(m, cdb, 10, (void *)(uintptr_t)src, burst * 512u, false, &st)) {
            (void)msc_request_sense(m);
            spin_unlock_irqrestore(&g_msc_lock, irq);
            return false;
        }
        src += burst * 512u;
        cur += burst;
        rem -= burst;
    }
    spin_unlock_irqrestore(&g_msc_lock, irq);
    return true;
}

static bool msc_blk_flush(void *ctx) {
    (void)ctx;
    return true;
}

bool usb_msc_attach(struct usb_device *dev, const struct usb_iface_info *iface) {
    if (!dev || !iface) return false;

    const struct usb_ep_info *ep_in = NULL;
    const struct usb_ep_info *ep_out = NULL;
    for (uint8_t i = 0; i < iface->ep_count; i++) {
        const struct usb_ep_info *ep = &iface->eps[i];
        if ((ep->attrs & 0x03u) != 0x02u) continue; /* Bulk only */
        if (ep->addr & 0x80u) ep_in = ep;
        else ep_out = ep;
    }
    if (!ep_in || !ep_out) return false;

    int slot = -1;
    for (int i = 0; i < USB_MAX_MSC; i++) {
        if (!g_mscs[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return false;

    if (!xhci_configure_endpoint(dev->hc, dev->slot_id, ep_in->dci,
                                 XHCI_EP_BULK_IN, ep_in->max_pkt, 0, 512u) ||
        !xhci_configure_endpoint(dev->hc, dev->slot_id, ep_out->dci,
                                 XHCI_EP_BULK_OUT, ep_out->max_pkt, 0, 512u)) {
        kprintf("[USB-MSC] Configure bulk endpoints failed (slot=%u)\n", dev->slot_id);
        return false;
    }

    struct usb_msc_dev *m = &g_mscs[slot];
    memset(m, 0, sizeof(*m));
    m->used        = true;
    m->dev         = dev;
    m->ep_in_addr  = ep_in->addr;
    m->ep_in_dci   = ep_in->dci;
    m->ep_out_addr = ep_out->addr;
    m->ep_out_dci  = ep_out->dci;
    m->next_tag    = 1u;
    m->blk_idx     = -1;

    /* 1. SCSI INQUIRY */
    uint8_t inq_cdb[6] = { 0x12u, 0, 0, 0, 36u, 0 };
    uint8_t inq[36];
    memset(inq, 0, sizeof(inq));
    uint8_t st = 0;
    if (msc_bot_cmd(m, inq_cdb, 6, inq, 36u, true, &st)) {
        char v[9], p[17];
        memcpy(v, inq + 8, 8);  v[8] = '\0';
        memcpy(p, inq + 16, 16); p[16] = '\0';
        for (int i = 7; i >= 0 && v[i] == ' '; i--) v[i] = '\0';
        for (int i = 15; i >= 0 && p[i] == ' '; i--) p[i] = '\0';
        ksnprintf(m->model, sizeof(m->model), "%s %s", v, p);
    } else {
        strcpy(m->model, "USB Mass Storage");
    }

    /* 2. TEST UNIT READY (with retries + REQUEST SENSE for Unit Attention). */
    bool ready = false;
    for (int tries = 0; tries < 5; tries++) {
        uint8_t tur[6] = { 0x00u, 0, 0, 0, 0, 0 };
        if (msc_bot_cmd(m, tur, 6, NULL, 0, false, &st)) {
            ready = true;
            break;
        }
        (void)msc_request_sense(m);
        pit_delay_ms_poll(50);
    }
    if (!ready) {
        kprintf("[USB-MSC] Device not ready (slot=%u)\n", dev->slot_id);
        m->used = false;
        return false;
    }

    /* 3. READ CAPACITY (10) */
    uint8_t cap_cdb[10] = { 0x25u, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t cap[8];
    memset(cap, 0, sizeof(cap));
    if (!msc_bot_cmd(m, cap_cdb, 10, cap, 8u, true, &st)) {
        kprintf("[USB-MSC] READ CAPACITY(10) failed (slot=%u)\n", dev->slot_id);
        m->used = false;
        return false;
    }
    uint32_t last_lba = ((uint32_t)cap[0] << 24) | ((uint32_t)cap[1] << 16) |
                        ((uint32_t)cap[2] << 8)  | (uint32_t)cap[3];
    uint32_t blk_sz   = ((uint32_t)cap[4] << 24) | ((uint32_t)cap[5] << 16) |
                        ((uint32_t)cap[6] << 8)  | (uint32_t)cap[7];
    if (blk_sz != 512u || last_lba == 0) {
        kprintf("[USB-MSC] Unsupported block size %u (slot=%u)\n", blk_sz, dev->slot_id);
        m->used = false;
        return false;
    }
    m->sectors = (uint64_t)last_lba + 1ULL;
    m->block_size = blk_sz;

    char name[16];
    ksnprintf(name, sizeof(name), "usb%d", slot);
    m->blk_idx = blk_register(name, BLK_TRANS_USB, m->sectors, m->model, m,
                              msc_blk_read, msc_blk_write_noflush, msc_blk_flush);
    if (m->blk_idx < 0) {
        m->used = false;
        return false;
    }

    kprintf("[OK] USB Storage %s attached: %s (%lu sectors, %lu MiB)\n",
            name, m->model, m->sectors, (m->sectors * 512ULL) / (1024ULL * 1024ULL));

    /* Attempt to mount BRUNOS64 FAT32 volume (if /disk is not yet mounted). */
    (void)vfs_try_mount_disk();
    return true;
}

void usb_msc_detach(struct usb_device *dev) {
    for (int i = 0; i < USB_MAX_MSC; i++) {
        struct usb_msc_dev *m = &g_mscs[i];
        if (!m->used || m->dev != dev) continue;
        blk_unregister_ctx(m);
        m->used = false;
        m->dev = NULL;
        m->blk_idx = -1;
    }
}

uint32_t usb_msc_count(void) {
    uint32_t n = 0;
    for (int i = 0; i < USB_MAX_MSC; i++) {
        if (g_mscs[i].used) n++;
    }
    return n;
}
