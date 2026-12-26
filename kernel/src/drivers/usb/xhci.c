#include "drivers/usb/xhci.h"

#include "arch/io.h"
#include "arch/spinlock.h"
#include "drivers/pci.h"
#include "drivers/pit.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

/* Capability register offsets (from cap_base) */
#define XHCI_CAP_CAPLENGTH  0x00u
#define XHCI_CAP_HCSPARAMS1 0x04u
#define XHCI_CAP_HCSPARAMS2 0x08u
#define XHCI_CAP_HCCPARAMS1 0x10u
#define XHCI_CAP_DBOFF      0x14u
#define XHCI_CAP_RTSOFF     0x18u

/* Operational register offsets (from op_base) */
#define XHCI_OP_USBCMD      0x00u
#define XHCI_OP_USBSTS      0x04u
#define XHCI_OP_PAGESIZE    0x08u
#define XHCI_OP_DNCTRL      0x14u
#define XHCI_OP_CRCR        0x18u
#define XHCI_OP_DCBAAP      0x30u
#define XHCI_OP_CONFIG      0x38u
#define XHCI_OP_PORTSC_BASE 0x400u

/* USBCMD bits */
#define USBCMD_RS           (1u << 0)
#define USBCMD_HCRST        (1u << 1)
#define USBCMD_INTE         (1u << 2)

/* USBSTS bits */
#define USBSTS_HCH          (1u << 0)
#define USBSTS_HSE          (1u << 2)
#define USBSTS_EINT         (1u << 3)
#define USBSTS_PCD          (1u << 4)
#define USBSTS_CNR          (1u << 11)

/* PORTSC bits */
#define PORTSC_CCS          (1u << 0)
#define PORTSC_PED          (1u << 1) /* RW1C: NEVER echo back as 1! */
#define PORTSC_PR           (1u << 4)
#define PORTSC_PLS_MASK     (0xFu << 5)
#define PORTSC_PP           (1u << 9)
#define PORTSC_SPEED_SHIFT  10u
#define PORTSC_SPEED_MASK   (0xFu << 10)
#define PORTSC_CSC          (1u << 17)
#define PORTSC_PEC          (1u << 18)
#define PORTSC_WRC          (1u << 19)
#define PORTSC_OCC          (1u << 20)
#define PORTSC_PRC          (1u << 21)
#define PORTSC_PLC          (1u << 22)
#define PORTSC_CEC          (1u << 23)
#define PORTSC_WPR          (1u << 31)
#define PORTSC_CHANGE_BITS  (PORTSC_CSC | PORTSC_PEC | PORTSC_WRC | \
                             PORTSC_OCC | PORTSC_PRC | PORTSC_PLC | PORTSC_CEC)

/* Runtime interrupter 0 offsets (from rt_base + 0x20) */
#define XHCI_IR_IMAN        0x00u
#define XHCI_IR_IMOD        0x04u
#define XHCI_IR_ERSTSZ      0x08u
#define XHCI_IR_ERSTBA      0x10u
#define XHCI_IR_ERDP        0x18u

/* TRB types */
#define TRB_TYPE_NORMAL      1u
#define TRB_TYPE_SETUP       2u
#define TRB_TYPE_DATA        3u
#define TRB_TYPE_STATUS      4u
#define TRB_TYPE_LINK        6u
#define TRB_TYPE_ENABLE_SLOT 9u
#define TRB_TYPE_DISABLE_SLOT 10u
#define TRB_TYPE_ADDR_DEV    11u
#define TRB_TYPE_CONFIG_EP   12u
#define TRB_TYPE_EVAL_CTX    13u
#define TRB_TYPE_RESET_EP    14u
#define TRB_TYPE_SET_TR_DEQ  16u
#define TRB_TYPE_TRANSFER_EV 32u
#define TRB_TYPE_CMD_COMP_EV 33u
#define TRB_TYPE_PORT_CHG_EV 34u

#define TRB_CYCLE            (1u << 0)
#define TRB_TC               (1u << 1)
#define TRB_ISP              (1u << 2)
#define TRB_IOC              (1u << 5)
#define TRB_IDT              (1u << 6)
#define TRB_DIR_IN           (1u << 16)
#define TRB_TYPE_SHIFT       10u

#define RING_TRB_COUNT       256u

struct xhci_erst_entry {
    uint64_t base_addr;
    uint32_t size;
    uint32_t reserved;
} __attribute__((packed));

static struct xhci_controller g_hcs[XHCI_MAX_CONTROLLERS];
static int g_hc_count = 0;
static spinlock_t g_ev_lock = SPINLOCK_INIT;

static inline uint32_t mmio_r32(const uint8_t *base, uint32_t off) {
    return *(const volatile uint32_t *)(base + off);
}
static inline void mmio_w32(uint8_t *base, uint32_t off, uint32_t val) {
    *(volatile uint32_t *)(base + off) = val;
}
static inline void mmio_w64(uint8_t *base, uint32_t off, uint64_t val) {
    mmio_w32(base, off, (uint32_t)(val & 0xFFFFFFFFu));
    mmio_w32(base, off + 4u, (uint32_t)(val >> 32));
}

static inline void *phys_to_va(uint64_t phys) {
    return (void *)(uintptr_t)(pmm_hhdm_offset() + phys);
}

static uint32_t xhci_ep0_mps_default(uint8_t speed) {
    switch (speed) {
    case XHCI_SPEED_LS: return 8u;
    case XHCI_SPEED_FS: return 8u;
    case XHCI_SPEED_HS: return 64u;
    case XHCI_SPEED_SS: return 512u;
    default:            return 64u;
    }
}

static uint32_t xhci_convert_interval(uint8_t speed, uint8_t ep_type, uint8_t bInterval) {
    /* xHCI Interval is 2^(val) * 125us microframes (0..15). */
    if (ep_type == XHCI_EP_BULK_IN || ep_type == XHCI_EP_BULK_OUT) {
        return 0u;
    }
    if (speed == XHCI_SPEED_HS || speed == XHCI_SPEED_SS) {
        if (bInterval < 1u) bInterval = 1u;
        if (bInterval > 16u) bInterval = 16u;
        return (uint32_t)(bInterval - 1u);
    }
    /* LS/FS bInterval is in 1 ms frames -> convert to 125 us exponent (floor log2(ms*8)). */
    uint32_t uf = (uint32_t)(bInterval ? bInterval : 8u) * 8u;
    uint32_t exp = 0;
    while ((1u << (exp + 1u)) <= uf && exp < 15u) {
        exp++;
    }
    if (exp < 3u) exp = 3u;
    return exp;
}

uint32_t xhci_read_portsc(struct xhci_controller *hc, uint8_t port) {
    if (!hc || port == 0 || port > hc->max_ports) return 0;
    return mmio_r32(hc->op_base, XHCI_OP_PORTSC_BASE + (uint32_t)(port - 1u) * 0x10u);
}

void xhci_write_portsc(struct xhci_controller *hc, uint8_t port, uint32_t val) {
    if (!hc || port == 0 || port > hc->max_ports) return;
    mmio_w32(hc->op_base, XHCI_OP_PORTSC_BASE + (uint32_t)(port - 1u) * 0x10u, val);
}

void xhci_clear_port_changes(struct xhci_controller *hc, uint8_t port) {
    uint32_t sc = xhci_read_portsc(hc, port);
    uint32_t clr = (sc & PORTSC_PP) | (sc & PORTSC_CHANGE_BITS);
    if (sc & PORTSC_CHANGE_BITS) {
        xhci_write_portsc(hc, port, clr);
    }
}

bool xhci_reset_root_port(struct xhci_controller *hc, uint8_t port, uint8_t *out_speed) {
    uint32_t sc = xhci_read_portsc(hc, port);
    if (!(sc & PORTSC_CCS)) {
        return false;
    }

    /* USB3 SuperSpeed ports typically auto-enable on connect; only reset if not PED. */
    uint8_t spd = (uint8_t)((sc & PORTSC_SPEED_MASK) >> PORTSC_SPEED_SHIFT);
    if (spd >= XHCI_SPEED_SS && (sc & PORTSC_PED)) {
        xhci_clear_port_changes(hc, port);
        if (out_speed) *out_speed = spd;
        return true;
    }

    /* Preserve PP, do NOT echo PED, clear stale change bits, assert PR. */
    uint32_t cmd = (sc & PORTSC_PP) | PORTSC_PR | (sc & PORTSC_CHANGE_BITS);
    xhci_write_portsc(hc, port, cmd);

    bool reset_done = false;
    for (uint32_t i = 0; i < 200u; i++) {
        pit_delay_ms_poll(1);
        sc = xhci_read_portsc(hc, port);
        if (!(sc & PORTSC_CCS)) {
            return false;
        }
        if ((sc & PORTSC_PRC) || (!(sc & PORTSC_PR) && (sc & PORTSC_PED))) {
            reset_done = true;
            break;
        }
    }
    if (!reset_done) {
        kprintf("[XHCI] Port %u reset timed out (PORTSC=0x%08x)\n", port, sc);
        return false;
    }

    /* Clear PRC and other RW1C bits without touching PED. */
    sc = xhci_read_portsc(hc, port);
    xhci_write_portsc(hc, port, (sc & PORTSC_PP) | (sc & PORTSC_CHANGE_BITS));
    pit_delay_ms_poll(10);

    sc = xhci_read_portsc(hc, port);
    if (!(sc & PORTSC_CCS) || !(sc & PORTSC_PED)) {
        return false;
    }
    if (out_speed) {
        *out_speed = (uint8_t)((sc & PORTSC_SPEED_MASK) >> PORTSC_SPEED_SHIFT);
    }
    return true;
}

static void ring_enqueue(struct xhci_trb *ring_va, uint64_t ring_phys,
                         uint32_t *enq, uint8_t *cycle,
                         uint64_t param, uint32_t status, uint32_t control,
                         uint64_t *out_trb_phys) {
    uint32_t idx = *enq;
    if (out_trb_phys) {
        *out_trb_phys = ring_phys + (uint64_t)idx * sizeof(struct xhci_trb);
    }
    ring_va[idx].param   = param;
    ring_va[idx].status  = status;
    __asm__ volatile("sfence" : : : "memory");
    ring_va[idx].control = (control & ~TRB_CYCLE) | (*cycle ? TRB_CYCLE : 0u);

    idx++;
    if (idx == RING_TRB_COUNT - 1u) {
        /* Update link TRB cycle bit and wrap to slot 0. */
        ring_va[idx].param   = ring_phys;
        ring_va[idx].status  = 0;
        __asm__ volatile("sfence" : : : "memory");
        ring_va[idx].control = (TRB_TYPE_LINK << TRB_TYPE_SHIFT) | TRB_TC |
                               (*cycle ? TRB_CYCLE : 0u);
        idx = 0;
        *cycle ^= 1u;
    }
    *enq = idx;
}

static void handle_event_trb(struct xhci_controller *hc, const struct xhci_trb *ev) {
    uint32_t type = (ev->control >> TRB_TYPE_SHIFT) & 0x3Fu;
    uint32_t cc   = (ev->status >> 24) & 0xFFu;

    if (type == TRB_TYPE_CMD_COMP_EV) {
        if (ev->param == hc->cmd_expected_phys || hc->cmd_expected_phys == 0) {
            hc->cmd_cc = cc;
            hc->cmd_slot_id = (uint8_t)((ev->control >> 24) & 0xFFu);
            hc->cmd_done = true;
        }
    } else if (type == TRB_TYPE_TRANSFER_EV) {
        uint8_t slot_id = (uint8_t)((ev->control >> 24) & 0xFFu);
        uint8_t dci     = (uint8_t)((ev->control >> 16) & 0x1Fu);
        uint32_t rem    = ev->status & 0x00FFFFFFu;
        if (slot_id >= 1u && slot_id <= XHCI_MAX_SLOTS && dci >= 1u && dci < XHCI_MAX_DCIS) {
            struct xhci_ep_state *ep = &hc->slots[slot_id].eps[dci];
            ep->cc = cc;
            ep->remaining = rem;
            ep->done = true;
            if (ep->intr_cb != NULL) {
                xhci_intr_cb_t cb = ep->intr_cb;
                void *ctx = ep->intr_ctx;
                ep->done = false;
                cb(ctx, cc, rem);
            }
        }
    } else if (type == TRB_TYPE_PORT_CHG_EV) {
        uint8_t port = (uint8_t)((ev->param >> 24) & 0xFFu);
        if (port >= 1u && port <= 31u) {
            hc->port_csc_mask |= (1u << port);
        }
    }
}

void xhci_poll_events(struct xhci_controller *hc) {
    if (!hc || !hc->present || !hc->ev_ring_va) return;

    uint64_t irq = spin_lock_irqsave(&g_ev_lock);
    uint32_t processed = 0;
    uint8_t *ir0 = hc->rt_base + 0x20u;

    /* Acknowledge pending EINT/PCD status if set. */
    uint32_t sts = mmio_r32(hc->op_base, XHCI_OP_USBSTS);
    if (sts & (USBSTS_EINT | USBSTS_PCD)) {
        mmio_w32(hc->op_base, XHCI_OP_USBSTS, sts & (USBSTS_EINT | USBSTS_PCD));
    }

    while (processed < RING_TRB_COUNT) {
        struct xhci_trb *ev = &hc->ev_ring_va[hc->ev_deq];
        uint32_t ctrl = ev->control;
        if ((ctrl & TRB_CYCLE) != (hc->ev_cycle ? TRB_CYCLE : 0u)) {
            break;
        }
        __asm__ volatile("lfence" : : : "memory");
        struct xhci_trb copy = *ev;

        hc->ev_deq++;
        if (hc->ev_deq >= RING_TRB_COUNT) {
            hc->ev_deq = 0;
            hc->ev_cycle ^= 1u;
        }
        processed++;

        /* Release lock while invoking interrupt callback (which may enqueue next TRB). */
        spin_unlock_irqrestore(&g_ev_lock, irq);
        handle_event_trb(hc, &copy);
        irq = spin_lock_irqsave(&g_ev_lock);
    }

    if (processed > 0) {
        uint64_t erdp = (hc->ev_ring_phys + (uint64_t)hc->ev_deq * sizeof(struct xhci_trb)) | (1ULL << 3);
        mmio_w64(ir0, XHCI_IR_ERDP, erdp);
        uint32_t iman = mmio_r32(ir0, XHCI_IR_IMAN);
        if (iman & 1u) {
            mmio_w32(ir0, XHCI_IR_IMAN, iman | 1u);
        }
    }
    spin_unlock_irqrestore(&g_ev_lock, irq);
}

static bool xhci_submit_cmd(struct xhci_controller *hc,
                            uint64_t param, uint32_t status, uint32_t control,
                            uint32_t *out_cc, uint8_t *out_slot_id, uint32_t timeout_ms) {
    if (!hc || !hc->present) return false;

    uint64_t trb_phys = 0;
    hc->cmd_done = false;
    hc->cmd_cc = 0;
    hc->cmd_slot_id = 0;

    uint64_t irq = spin_lock_irqsave(&g_ev_lock);
    ring_enqueue(hc->cmd_ring_va, hc->cmd_ring_phys,
                 &hc->cmd_enq, &hc->cmd_cycle,
                 param, status, control, &trb_phys);
    hc->cmd_expected_phys = trb_phys;
    __asm__ volatile("sfence" : : : "memory");
    hc->db_base[0] = 0; /* Command ring doorbell */
    spin_unlock_irqrestore(&g_ev_lock, irq);

    for (uint32_t i = 0; i < timeout_ms; i++) {
        xhci_poll_events(hc);
        if (hc->cmd_done) {
            if (out_cc) *out_cc = hc->cmd_cc;
            if (out_slot_id) *out_slot_id = hc->cmd_slot_id;
            return hc->cmd_cc == XHCI_CC_SUCCESS;
        }
        pit_delay_ms_poll(1);
    }
    kprintf("[XHCI] Command timed out (type=%u)\n", (control >> TRB_TYPE_SHIFT) & 0x3Fu);
    return false;
}

static bool xhci_alloc_ep_ring(struct xhci_ep_state *ep) {
    if (ep->ring_phys != 0) {
        return true;
    }
    uint64_t phys = pmm_alloc_page_low32_zeroed();
    if (phys == 0) return false;
    ep->ring_phys = phys;
    ep->ring_va = (struct xhci_trb *)phys_to_va(phys);
    ep->enq = 0;
    ep->cycle = 1;
    return true;
}

static uint32_t *ctx_ptr(uint8_t *base, uint32_t index, uint8_t ctx_size) {
    return (uint32_t *)(base + (size_t)index * ctx_size);
}

uint8_t xhci_enable_slot(struct xhci_controller *hc) {
    uint32_t cc = 0;
    uint8_t slot_id = 0;
    if (!xhci_submit_cmd(hc, 0, 0, (TRB_TYPE_ENABLE_SLOT << TRB_TYPE_SHIFT),
                         &cc, &slot_id, 500u)) {
        return 0;
    }
    if (slot_id == 0 || slot_id > hc->max_slots || slot_id > XHCI_MAX_SLOTS) {
        return 0;
    }

    struct xhci_slot *sl = &hc->slots[slot_id];
    memset(sl, 0, sizeof(*sl));
    sl->dev_ctx_phys = pmm_alloc_page_low32_zeroed();
    sl->in_ctx_phys  = pmm_alloc_page_low32_zeroed();
    if (sl->dev_ctx_phys == 0 || sl->in_ctx_phys == 0) {
        if (sl->dev_ctx_phys) pmm_free_page(sl->dev_ctx_phys);
        if (sl->in_ctx_phys)  pmm_free_page(sl->in_ctx_phys);
        sl->dev_ctx_phys = 0;
        sl->in_ctx_phys = 0;
        (void)xhci_submit_cmd(hc, 0, 0,
                              (TRB_TYPE_DISABLE_SLOT << TRB_TYPE_SHIFT) | ((uint32_t)slot_id << 24),
                              NULL, NULL, 200u);
        return 0;
    }
    sl->dev_ctx_va = (uint8_t *)phys_to_va(sl->dev_ctx_phys);
    sl->in_ctx_va  = (uint8_t *)phys_to_va(sl->in_ctx_phys);
    sl->active = true;
    hc->dcbaa_va[slot_id] = sl->dev_ctx_phys;
    __asm__ volatile("sfence" : : : "memory");
    return slot_id;
}

bool xhci_address_device(struct xhci_controller *hc, uint8_t slot_id,
                         uint8_t root_port, uint32_t route_string,
                         uint8_t speed, uint8_t tt_hub_slot, uint8_t tt_port) {
    if (!hc || slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return false;
    struct xhci_slot *sl = &hc->slots[slot_id];
    if (!sl->active) return false;

    sl->root_port = root_port;
    sl->speed = speed;
    sl->route_string = route_string & 0xFFFFFu;
    sl->tt_hub_slot = tt_hub_slot;
    sl->tt_port = tt_port;

    struct xhci_ep_state *ep0 = &sl->eps[1];
    if (!xhci_alloc_ep_ring(ep0)) return false;
    ep0->configured = true;
    ep0->ep_type = XHCI_EP_CTRL;
    ep0->max_pkt = (uint16_t)xhci_ep0_mps_default(speed);

    memset(sl->in_ctx_va, 0, PAGE_SIZE);
    uint32_t *icc = ctx_ptr(sl->in_ctx_va, 0, hc->ctx_size);
    icc[1] = (1u << 0) | (1u << 1); /* Add Slot + EP0 */

    uint32_t *sc = ctx_ptr(sl->in_ctx_va, 1, hc->ctx_size);
    sc[0] = (sl->route_string) | ((uint32_t)speed << 20) | (1u << 27); /* Context Entries = 1 */
    sc[1] = ((uint32_t)root_port << 16);
    if (tt_hub_slot != 0) {
        /* LS/FS device behind a High-Speed hub needs Transaction Translator info. */
        sc[2] = ((uint32_t)tt_hub_slot) | ((uint32_t)tt_port << 8);
    }

    uint32_t *ep0c = ctx_ptr(sl->in_ctx_va, 2, hc->ctx_size);
    ep0c[1] = (3u << 1) | (XHCI_EP_CTRL << 3) | ((uint32_t)ep0->max_pkt << 16); /* CErr=3 */
    uint64_t trdp = ep0->ring_phys | (ep0->cycle ? 1ULL : 0ULL);
    ep0c[2] = (uint32_t)(trdp & 0xFFFFFFFFu);
    ep0c[3] = (uint32_t)(trdp >> 32);
    ep0c[4] = 8u; /* Avg TRB length */

    __asm__ volatile("sfence" : : : "memory");
    uint32_t cc = 0;
    return xhci_submit_cmd(hc, sl->in_ctx_phys, 0,
                           (TRB_TYPE_ADDR_DEV << TRB_TYPE_SHIFT) | ((uint32_t)slot_id << 24),
                           &cc, NULL, 1000u);
}

bool xhci_evaluate_ep0_mps(struct xhci_controller *hc, uint8_t slot_id, uint16_t mps) {
    if (!hc || slot_id == 0 || slot_id > XHCI_MAX_SLOTS || mps == 0) return false;
    struct xhci_slot *sl = &hc->slots[slot_id];
    if (!sl->active) return false;

    sl->eps[1].max_pkt = mps;
    memset(sl->in_ctx_va, 0, PAGE_SIZE);
    uint32_t *icc = ctx_ptr(sl->in_ctx_va, 0, hc->ctx_size);
    icc[1] = (1u << 1); /* Evaluate EP0 */

    uint32_t *ep0c = ctx_ptr(sl->in_ctx_va, 2, hc->ctx_size);
    ep0c[1] = ((uint32_t)mps << 16);

    __asm__ volatile("sfence" : : : "memory");
    return xhci_submit_cmd(hc, sl->in_ctx_phys, 0,
                           (TRB_TYPE_EVAL_CTX << TRB_TYPE_SHIFT) | ((uint32_t)slot_id << 24),
                           NULL, NULL, 500u);
}

bool xhci_configure_hub_slot(struct xhci_controller *hc, uint8_t slot_id,
                             uint8_t num_ports, uint8_t ttt, bool mtt) {
    if (!hc || slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return false;
    struct xhci_slot *sl = &hc->slots[slot_id];
    if (!sl->active) return false;

    memset(sl->in_ctx_va, 0, PAGE_SIZE);
    uint32_t *icc = ctx_ptr(sl->in_ctx_va, 0, hc->ctx_size);
    icc[1] = (1u << 0); /* Slot context only */

    uint32_t *dst_sc = ctx_ptr(sl->in_ctx_va, 1, hc->ctx_size);
    uint32_t *cur_sc = ctx_ptr(sl->dev_ctx_va, 0, hc->ctx_size);
    memcpy(dst_sc, cur_sc, hc->ctx_size);

    /* Mark as Hub (DW0 bit 26), set MTT if HS hub (DW0 bit 25), Number of Ports (DW1 bits 31:24). */
    dst_sc[0] |= (1u << 26);
    if (mtt) dst_sc[0] |= (1u << 25);
    dst_sc[1] = (dst_sc[1] & 0x00FFFFFFu) | ((uint32_t)num_ports << 24);
    if (sl->speed == XHCI_SPEED_HS) {
        dst_sc[2] = (dst_sc[2] & ~(3u << 16)) | ((uint32_t)(ttt & 3u) << 16);
    }

    __asm__ volatile("sfence" : : : "memory");
    return xhci_submit_cmd(hc, sl->in_ctx_phys, 0,
                           (TRB_TYPE_CONFIG_EP << TRB_TYPE_SHIFT) | ((uint32_t)slot_id << 24),
                           NULL, NULL, 500u);
}

bool xhci_configure_endpoint(struct xhci_controller *hc, uint8_t slot_id,
                             uint8_t dci, uint8_t ep_type, uint16_t max_pkt,
                             uint8_t interval, uint32_t avg_trb_len) {
    if (!hc || slot_id == 0 || slot_id > XHCI_MAX_SLOTS || dci < 2u || dci >= XHCI_MAX_DCIS) {
        return false;
    }
    struct xhci_slot *sl = &hc->slots[slot_id];
    if (!sl->active) return false;

    struct xhci_ep_state *ep = &sl->eps[dci];
    if (!xhci_alloc_ep_ring(ep)) return false;
    ep->configured = true;
    ep->ep_type = ep_type;
    ep->max_pkt = max_pkt;
    ep->interval = interval;

    memset(sl->in_ctx_va, 0, PAGE_SIZE);
    uint32_t *icc = ctx_ptr(sl->in_ctx_va, 0, hc->ctx_size);
    icc[1] = (1u << 0) | (1u << dci);

    uint32_t *dst_sc = ctx_ptr(sl->in_ctx_va, 1, hc->ctx_size);
    uint32_t *cur_sc = ctx_ptr(sl->dev_ctx_va, 0, hc->ctx_size);
    memcpy(dst_sc, cur_sc, hc->ctx_size);

    uint32_t cur_entries = (dst_sc[0] >> 27) & 0x1Fu;
    if (dci > cur_entries) {
        dst_sc[0] = (dst_sc[0] & ~(0x1Fu << 27)) | ((uint32_t)dci << 27);
    }

    uint32_t *epc = ctx_ptr(sl->in_ctx_va, 1u + dci, hc->ctx_size);
    uint32_t xhci_int = xhci_convert_interval(sl->speed, ep_type, interval);
    uint16_t mps = (uint16_t)(max_pkt & 0x7FFu);
    uint32_t max_burst = (max_pkt >> 11) & 0x3u;
    epc[0] = (xhci_int << 16);
    epc[1] = (3u << 1) | ((uint32_t)ep_type << 3) | (max_burst << 8) | ((uint32_t)mps << 16);
    uint64_t trdp = ep->ring_phys | (ep->cycle ? 1ULL : 0ULL);
    epc[2] = (uint32_t)(trdp & 0xFFFFFFFFu);
    epc[3] = (uint32_t)(trdp >> 32);
    epc[4] = avg_trb_len | (((ep_type == XHCI_EP_INTR_IN || ep_type == XHCI_EP_INTR_OUT) ? (uint32_t)mps : 0u) << 16);

    __asm__ volatile("sfence" : : : "memory");
    uint32_t cc = 0;
    return xhci_submit_cmd(hc, sl->in_ctx_phys, 0,
                           (TRB_TYPE_CONFIG_EP << TRB_TYPE_SHIFT) | ((uint32_t)slot_id << 24),
                           &cc, NULL, 500u);
}

bool xhci_reset_endpoint(struct xhci_controller *hc, uint8_t slot_id, uint8_t dci) {
    if (!hc || slot_id == 0 || slot_id > XHCI_MAX_SLOTS || dci < 1u || dci >= XHCI_MAX_DCIS) {
        return false;
    }
    struct xhci_slot *sl = &hc->slots[slot_id];
    if (!sl->active || !sl->eps[dci].configured) return false;

    uint32_t ctrl = (TRB_TYPE_RESET_EP << TRB_TYPE_SHIFT) |
                    ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16);
    (void)xhci_submit_cmd(hc, 0, 0, ctrl, NULL, NULL, 500u);

    struct xhci_ep_state *ep = &sl->eps[dci];
    uint64_t deq = (ep->ring_phys + (uint64_t)ep->enq * sizeof(struct xhci_trb)) |
                   (ep->cycle ? 1ULL : 0ULL);
    uint32_t sctrl = (TRB_TYPE_SET_TR_DEQ << TRB_TYPE_SHIFT) |
                     ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16);
    return xhci_submit_cmd(hc, deq, 0, sctrl, NULL, NULL, 500u);
}

void xhci_disable_slot(struct xhci_controller *hc, uint8_t slot_id) {
    if (!hc || slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return;
    struct xhci_slot *sl = &hc->slots[slot_id];
    if (!sl->active) return;

    (void)xhci_submit_cmd(hc, 0, 0,
                          (TRB_TYPE_DISABLE_SLOT << TRB_TYPE_SHIFT) | ((uint32_t)slot_id << 24),
                          NULL, NULL, 300u);

    hc->dcbaa_va[slot_id] = 0;
    __asm__ volatile("sfence" : : : "memory");

    for (uint32_t d = 0; d < XHCI_MAX_DCIS; d++) {
        if (sl->eps[d].ring_phys != 0) {
            pmm_free_page(sl->eps[d].ring_phys);
        }
    }
    if (sl->dev_ctx_phys != 0) pmm_free_page(sl->dev_ctx_phys);
    if (sl->in_ctx_phys != 0)  pmm_free_page(sl->in_ctx_phys);
    memset(sl, 0, sizeof(*sl));
}

static bool wait_ep_done(struct xhci_controller *hc, struct xhci_ep_state *ep, uint32_t timeout_ms) {
    for (uint32_t i = 0; i < timeout_ms; i++) {
        xhci_poll_events(hc);
        if (ep->done) return true;
        pit_delay_ms_poll(1);
    }
    return false;
}

bool xhci_control_transfer(struct xhci_controller *hc, uint8_t slot_id,
                           const struct xhci_usb_setup *setup,
                           void *data, uint16_t len, bool dir_in,
                           uint32_t timeout_ms) {
    if (!hc || slot_id == 0 || slot_id > XHCI_MAX_SLOTS || setup == NULL) return false;
    struct xhci_slot *sl = &hc->slots[slot_id];
    if (!sl->active || !sl->eps[1].configured) return false;

    struct xhci_ep_state *ep0 = &sl->eps[1];
    uint64_t bounce_phys = 0;
    uint8_t *bounce_va = NULL;
    if (len > 0) {
        if (len > PAGE_SIZE) return false;
        bounce_phys = pmm_alloc_page_low32_zeroed();
        if (bounce_phys == 0) return false;
        bounce_va = (uint8_t *)phys_to_va(bounce_phys);
        if (!dir_in && data != NULL) {
            memcpy(bounce_va, data, len);
        }
    }

    uint64_t setup_q = 0;
    memcpy(&setup_q, setup, 8);
    uint32_t trt = (len == 0) ? 0u : (dir_in ? 3u : 2u);

    ep0->done = false;
    ep0->cc = 0;
    ep0->remaining = 0;

    uint64_t irq = spin_lock_irqsave(&g_ev_lock);
    ring_enqueue(ep0->ring_va, ep0->ring_phys, &ep0->enq, &ep0->cycle,
                 setup_q, 8u, (TRB_TYPE_SETUP << TRB_TYPE_SHIFT) | TRB_IDT | (trt << 16), NULL);

    if (len > 0) {
        uint32_t dctrl = (TRB_TYPE_DATA << TRB_TYPE_SHIFT) | (dir_in ? TRB_DIR_IN : 0u);
        ring_enqueue(ep0->ring_va, ep0->ring_phys, &ep0->enq, &ep0->cycle,
                     bounce_phys, (uint32_t)len, dctrl, NULL);
    }

    /* Status stage direction is opposite of Data stage (or IN if no data stage). */
    uint32_t sdir = (len > 0 && dir_in) ? 0u : TRB_DIR_IN;
    ring_enqueue(ep0->ring_va, ep0->ring_phys, &ep0->enq, &ep0->cycle,
                 0, 0, (TRB_TYPE_STATUS << TRB_TYPE_SHIFT) | TRB_IOC | sdir, NULL);

    __asm__ volatile("sfence" : : : "memory");
    hc->db_base[slot_id] = 1u; /* DCI 1 = EP0 */
    spin_unlock_irqrestore(&g_ev_lock, irq);

    bool ok = wait_ep_done(hc, ep0, timeout_ms);
    if (ok && (ep0->cc == XHCI_CC_SUCCESS || ep0->cc == XHCI_CC_SHORT_PACKET)) {
        if (len > 0 && dir_in && data != NULL) {
            memcpy(data, bounce_va, len);
        }
        if (bounce_phys) pmm_free_page(bounce_phys);
        return true;
    }

    if (ok && ep0->cc == XHCI_CC_STALL) {
        (void)xhci_reset_endpoint(hc, slot_id, 1u);
    }
    if (bounce_phys) pmm_free_page(bounce_phys);
    return false;
}

bool xhci_bulk_transfer(struct xhci_controller *hc, uint8_t slot_id, uint8_t dci,
                        void *buf, uint32_t len, bool dir_in,
                        uint32_t timeout_ms, uint32_t *out_actual, uint32_t *out_cc) {
    if (!hc || slot_id == 0 || slot_id > XHCI_MAX_SLOTS || dci < 2u || dci >= XHCI_MAX_DCIS) {
        return false;
    }
    if (len == 0) {
        if (out_actual) *out_actual = 0;
        if (out_cc) *out_cc = XHCI_CC_SUCCESS;
        return true;
    }
    struct xhci_slot *sl = &hc->slots[slot_id];
    if (!sl->active || !sl->eps[dci].configured) return false;
    struct xhci_ep_state *ep = &sl->eps[dci];

    /* Bounce-buffer in 4 KiB low32 chunks so arbitrary kernel buffers work even with >4G RAM. */
    uint64_t bounce_phys = pmm_alloc_page_low32_zeroed();
    if (bounce_phys == 0) return false;
    uint8_t *bounce_va = (uint8_t *)phys_to_va(bounce_phys);
    uint8_t *ptr = (uint8_t *)buf;
    uint32_t done_total = 0;
    uint32_t last_cc = XHCI_CC_SUCCESS;
    bool all_ok = true;

    while (done_total < len) {
        uint32_t chunk = len - done_total;
        if (chunk > PAGE_SIZE) chunk = PAGE_SIZE;
        if (!dir_in) {
            memcpy(bounce_va, ptr + done_total, chunk);
        }

        ep->done = false;
        ep->cc = 0;
        ep->remaining = 0;

        uint64_t irq = spin_lock_irqsave(&g_ev_lock);
        ring_enqueue(ep->ring_va, ep->ring_phys, &ep->enq, &ep->cycle,
                     bounce_phys, chunk,
                     (TRB_TYPE_NORMAL << TRB_TYPE_SHIFT) | TRB_IOC | TRB_ISP, NULL);
        __asm__ volatile("sfence" : : : "memory");
        hc->db_base[slot_id] = dci;
        spin_unlock_irqrestore(&g_ev_lock, irq);

        bool completed = wait_ep_done(hc, ep, timeout_ms);
        if (!completed) {
            all_ok = false;
            last_cc = 0;
            break;
        }
        last_cc = ep->cc;
        uint32_t actual = (ep->remaining <= chunk) ? (chunk - ep->remaining) : 0;
        if (dir_in && actual > 0) {
            memcpy(ptr + done_total, bounce_va, actual);
        }
        done_total += actual;

        if (last_cc == XHCI_CC_SHORT_PACKET) {
            break;
        }
        if (last_cc != XHCI_CC_SUCCESS) {
            all_ok = false;
            break;
        }
    }

    pmm_free_page(bounce_phys);
    if (out_actual) *out_actual = done_total;
    if (out_cc) *out_cc = last_cc;
    return all_ok;
}

bool xhci_set_intr_handler(struct xhci_controller *hc, uint8_t slot_id, uint8_t dci,
                           xhci_intr_cb_t cb, void *ctx,
                           uint64_t dma_buf_phys, uint16_t len) {
    if (!hc || slot_id == 0 || slot_id > XHCI_MAX_SLOTS || dci < 2u || dci >= XHCI_MAX_DCIS) {
        return false;
    }
    struct xhci_ep_state *ep = &hc->slots[slot_id].eps[dci];
    if (!ep->configured) return false;
    ep->intr_cb = cb;
    ep->intr_ctx = ctx;
    ep->intr_buf_phys = dma_buf_phys;
    ep->intr_len = len;
    return true;
}

bool xhci_queue_intr_in(struct xhci_controller *hc, uint8_t slot_id, uint8_t dci) {
    if (!hc || slot_id == 0 || slot_id > XHCI_MAX_SLOTS || dci < 2u || dci >= XHCI_MAX_DCIS) {
        return false;
    }
    struct xhci_slot *sl = &hc->slots[slot_id];
    if (!sl->active || !sl->eps[dci].configured) return false;
    struct xhci_ep_state *ep = &sl->eps[dci];
    if (ep->intr_buf_phys == 0 || ep->intr_len == 0) return false;

    uint64_t irq = spin_lock_irqsave(&g_ev_lock);
    ring_enqueue(ep->ring_va, ep->ring_phys, &ep->enq, &ep->cycle,
                 ep->intr_buf_phys, ep->intr_len,
                 (TRB_TYPE_NORMAL << TRB_TYPE_SHIFT) | TRB_IOC | TRB_ISP, NULL);
    __asm__ volatile("sfence" : : : "memory");
    hc->db_base[slot_id] = dci;
    spin_unlock_irqrestore(&g_ev_lock, irq);
    return true;
}

static void xhci_bios_handoff(struct xhci_controller *hc) {
    uint32_t hcc1 = mmio_r32(hc->cap_base, XHCI_CAP_HCCPARAMS1);
    uint32_t ext_off = ((hcc1 >> 16) & 0xFFFFu) * 4u;
    if (ext_off == 0) return;

    for (uint32_t hop = 0; hop < 64u && ext_off != 0; hop++) {
        uint32_t val = mmio_r32(hc->cap_base, ext_off);
        uint8_t cap_id = (uint8_t)(val & 0xFFu);
        if (cap_id == 1u) { /* USB Legacy Support (USBLEGSUP) */
            if (val & (1u << 16)) { /* BIOS Owned Semaphore */
                mmio_w32(hc->cap_base, ext_off, val | (1u << 24)); /* Set OS Owned */
                bool released = false;
                for (uint32_t i = 0; i < 1000u; i++) {
                    uint32_t cur = mmio_r32(hc->cap_base, ext_off);
                    if ((cur & (1u << 16)) == 0) {
                        released = true;
                        break;
                    }
                    pit_delay_ms_poll(1);
                }
                kprintf("[XHCI] BIOS handoff %s (USBLEGSUP=0x%08x)\n",
                        released ? "OK" : "timed out",
                        mmio_r32(hc->cap_base, ext_off));
            }
            /* Clear SMI enables and sticky status bits in USBLEGCTLSTS (+4). */
            uint32_t ctl = mmio_r32(hc->cap_base, ext_off + 4u);
            ctl &= ~0x0000E01Fu;
            ctl |= 0xE0000000u;
            mmio_w32(hc->cap_base, ext_off + 4u, ctl);
            return;
        }
        uint32_t next = ((val >> 8) & 0xFFu) * 4u;
        if (next == 0) break;
        ext_off += next;
    }
}

static void xhci_intel_port_routing(const struct pci_device *dev) {
    /* Intel Lynx Point-LP (8086:9C31) and Series 7/8/9 xHCI port routing from EHCI -> xHCI. */
    if (dev->vendor_id != 0x8086u) return;

    uint32_t usb3prm  = pci_read32(dev->bus, dev->slot, dev->func, 0xDCu);
    uint32_t xusb2prm = pci_read32(dev->bus, dev->slot, dev->func, 0xD4u);
    bool routed = false;

    if (usb3prm != 0 && usb3prm != 0xFFFFFFFFu) {
        pci_write32(dev->bus, dev->slot, dev->func, 0xD8u, usb3prm);
        routed = true;
    }
    if (xusb2prm != 0 && xusb2prm != 0xFFFFFFFFu) {
        pci_write32(dev->bus, dev->slot, dev->func, 0xD0u, xusb2prm);
        routed = true;
    }
    if (routed) {
        kprintf("[XHCI] Intel port routing enabled (XUSB2PR=0x%x, USB3_PSSEN=0x%x)\n",
                xusb2prm, usb3prm);
    }
}

static bool xhci_init_one(const struct pci_device *dev, struct xhci_controller *hc) {
    memset(hc, 0, sizeof(*hc));
    hc->bus = dev->bus;
    hc->slot = dev->slot;
    hc->func = dev->func;
    hc->vendor_id = dev->vendor_id;
    hc->device_id = dev->device_id;

    uint64_t bar0 = pci_read_bar64(dev, 0);
    if (bar0 == 0 || (bar0 & 1u)) {
        kprintf("[WARN] xHCI %02x:%02x.%u invalid BAR0\n", dev->bus, dev->slot, dev->func);
        return false;
    }

    pci_enable_mem_busmaster(dev);

    hc->cap_base = (uint8_t *)vmm_map_mmio(bar0, 0x10000u);
    if (hc->cap_base == NULL) {
        kprintf("[WARN] xHCI MMIO map failed for BAR0=0x%lx\n", bar0);
        return false;
    }

    uint8_t caplen = *(const volatile uint8_t *)(hc->cap_base + XHCI_CAP_CAPLENGTH);
    uint32_t hcs1  = mmio_r32(hc->cap_base, XHCI_CAP_HCSPARAMS1);
    uint32_t hcs2  = mmio_r32(hc->cap_base, XHCI_CAP_HCSPARAMS2);
    uint32_t hcc1  = mmio_r32(hc->cap_base, XHCI_CAP_HCCPARAMS1);
    uint32_t dboff = mmio_r32(hc->cap_base, XHCI_CAP_DBOFF) & ~0x3u;
    uint32_t rtsoff = mmio_r32(hc->cap_base, XHCI_CAP_RTSOFF) & ~0x1Fu;

    hc->op_base = hc->cap_base + caplen;
    hc->rt_base = hc->cap_base + rtsoff;
    hc->db_base = (uint32_t *)(hc->cap_base + dboff);
    hc->max_slots = (uint8_t)(hcs1 & 0xFFu);
    hc->max_ports = (uint8_t)((hcs1 >> 24) & 0xFFu);
    hc->csz64 = (hcc1 & (1u << 2)) != 0;
    hc->ctx_size = hc->csz64 ? 64u : 32u;

    /* Step 1: Take ownership from BIOS and enable Intel port routing before reset. */
    xhci_bios_handoff(hc);
    xhci_intel_port_routing(dev);

    /* Step 2: Halt controller if running. */
    uint32_t cmd = mmio_r32(hc->op_base, XHCI_OP_USBCMD);
    cmd &= ~USBCMD_RS;
    mmio_w32(hc->op_base, XHCI_OP_USBCMD, cmd);
    for (uint32_t i = 0; i < 200u; i++) {
        if (mmio_r32(hc->op_base, XHCI_OP_USBSTS) & USBSTS_HCH) break;
        pit_delay_ms_poll(1);
    }

    /* Step 3: Reset controller. */
    mmio_w32(hc->op_base, XHCI_OP_USBCMD, USBCMD_HCRST);
    bool reset_ok = false;
    for (uint32_t i = 0; i < 500u; i++) {
        uint32_t c = mmio_r32(hc->op_base, XHCI_OP_USBCMD);
        uint32_t s = mmio_r32(hc->op_base, XHCI_OP_USBSTS);
        if ((c & USBCMD_HCRST) == 0 && (s & USBSTS_CNR) == 0) {
            reset_ok = true;
            break;
        }
        pit_delay_ms_poll(1);
    }
    if (!reset_ok) {
        kprintf("[WARN] xHCI %02x:%02x.%u reset timed out\n", dev->bus, dev->slot, dev->func);
        return false;
    }

    /* Step 4: Configure MaxSlotsEn. */
    uint8_t en_slots = hc->max_slots;
    if (en_slots > XHCI_MAX_SLOTS) en_slots = XHCI_MAX_SLOTS;
    mmio_w32(hc->op_base, XHCI_OP_CONFIG, (uint32_t)en_slots);
    mmio_w32(hc->op_base, XHCI_OP_DNCTRL, 0);

    /* Step 5: Allocate DCBAA (<4G) and Scratchpad Buffers (REQUIRED on real Intel xHCI!). */
    hc->dcbaa_phys = pmm_alloc_page_low32_zeroed();
    if (hc->dcbaa_phys == 0) return false;
    hc->dcbaa_va = (uint64_t *)phys_to_va(hc->dcbaa_phys);

    uint32_t max_sp = ((hcs2 >> 21) & 0x1Fu) | (((hcs2 >> 27) & 0x1Fu) << 5);
    if (max_sp > 0) {
        hc->sp_arr_phys = pmm_alloc_page_low32_zeroed();
        hc->sp_buf_phys = (uint64_t *)kmalloc(sizeof(uint64_t) * max_sp);
        if (hc->sp_arr_phys == 0 || hc->sp_buf_phys == NULL) {
            kprintf("[WARN] xHCI scratchpad allocation failed (%u buffers)\n", max_sp);
            return false;
        }
        uint64_t *arr_va = (uint64_t *)phys_to_va(hc->sp_arr_phys);
        for (uint32_t i = 0; i < max_sp; i++) {
            uint64_t sp = pmm_alloc_page_low32_zeroed();
            if (sp == 0) {
                kprintf("[WARN] xHCI scratchpad page %u alloc failed\n", i);
                return false;
            }
            hc->sp_buf_phys[i] = sp;
            arr_va[i] = sp;
        }
        hc->sp_count = max_sp;
        hc->dcbaa_va[0] = hc->sp_arr_phys;
    }
    mmio_w64(hc->op_base, XHCI_OP_DCBAAP, hc->dcbaa_phys);

    /* Step 6: Allocate Command Ring (256 TRBs). */
    hc->cmd_ring_phys = pmm_alloc_page_low32_zeroed();
    if (hc->cmd_ring_phys == 0) return false;
    hc->cmd_ring_va = (struct xhci_trb *)phys_to_va(hc->cmd_ring_phys);
    hc->cmd_enq = 0;
    hc->cmd_cycle = 1;
    mmio_w64(hc->op_base, XHCI_OP_CRCR, hc->cmd_ring_phys | 1ULL);

    /* Step 7: Allocate Event Ring + ERST (1 segment). */
    hc->ev_ring_phys = pmm_alloc_page_low32_zeroed();
    hc->erst_phys    = pmm_alloc_page_low32_zeroed();
    if (hc->ev_ring_phys == 0 || hc->erst_phys == 0) return false;
    hc->ev_ring_va = (struct xhci_trb *)phys_to_va(hc->ev_ring_phys);
    hc->ev_deq = 0;
    hc->ev_cycle = 1;

    struct xhci_erst_entry *erst = (struct xhci_erst_entry *)phys_to_va(hc->erst_phys);
    erst[0].base_addr = hc->ev_ring_phys;
    erst[0].size = RING_TRB_COUNT;
    erst[0].reserved = 0;

    uint8_t *ir0 = hc->rt_base + 0x20u;
    mmio_w32(ir0, XHCI_IR_ERSTSZ, 1u);
    mmio_w64(ir0, XHCI_IR_ERDP, hc->ev_ring_phys);
    mmio_w64(ir0, XHCI_IR_ERSTBA, hc->erst_phys);
    mmio_w32(ir0, XHCI_IR_IMOD, 0x000000FAu); /* ~62.5 us moderation */
    mmio_w32(ir0, XHCI_IR_IMAN, 0x00000002u); /* Interrupt Enable (polled safely too) */

    /* Step 8: Start controller. */
    mmio_w32(hc->op_base, XHCI_OP_USBCMD, USBCMD_RS | USBCMD_INTE);
    bool running = false;
    for (uint32_t i = 0; i < 200u; i++) {
        if ((mmio_r32(hc->op_base, XHCI_OP_USBSTS) & USBSTS_HCH) == 0) {
            running = true;
            break;
        }
        pit_delay_ms_poll(1);
    }
    if (!running) {
        kprintf("[WARN] xHCI %02x:%02x.%u failed to start\n", dev->bus, dev->slot, dev->func);
        return false;
    }

    hc->present = true;
    kprintf("[OK] xHCI ready (%02x:%02x.%u %04x:%04x, BAR0=0x%lx, %u ports, %u slots, ctx=%uB, scratch=%u)\n",
            dev->bus, dev->slot, dev->func, dev->vendor_id, dev->device_id,
            bar0, hc->max_ports, en_slots, hc->ctx_size, max_sp);
    return true;
}

void xhci_init(void) {
    g_hc_count = 0;
    int total = pci_device_count();
    for (int i = 0; i < total && g_hc_count < XHCI_MAX_CONTROLLERS; i++) {
        struct pci_device dev;
        if (!pci_get_device(i, &dev)) continue;
        if (dev.class_code == 0x0Cu && dev.subclass == 0x03u && dev.prog_if == 0x30u) {
            if (xhci_init_one(&dev, &g_hcs[g_hc_count])) {
                g_hc_count++;
            }
        }
    }
    if (g_hc_count == 0) {
        kprintf("[INFO] No xHCI USB 3.0 controller detected\n");
    }
}

int xhci_controller_count(void) {
    return g_hc_count;
}

struct xhci_controller *xhci_get_controller(int idx) {
    if (idx < 0 || idx >= g_hc_count) return NULL;
    return &g_hcs[idx];
}
