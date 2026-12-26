#include "drivers/usb/usb.h"

#include "drivers/mouse.h"
#include "drivers/pit.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "proc/sched.h"

#define PORTSC_CCS (1u << 0)
#define PORTSC_CSC (1u << 17)

static struct usb_device g_devs[USB_MAX_DEVICES];
static struct usb_device *g_root_devs[XHCI_MAX_CONTROLLERS][32];
static bool g_poll_started = false;

static struct usb_device *alloc_usb_dev(void) {
    for (int i = 0; i < USB_MAX_DEVICES; i++) {
        if (!g_devs[i].active) {
            memset(&g_devs[i], 0, sizeof(g_devs[i]));
            g_devs[i].active = true;
            return &g_devs[i];
        }
    }
    return NULL;
}

static uint8_t ep_addr_to_dci(uint8_t ep_addr) {
    uint8_t ep_num = ep_addr & 0x0Fu;
    if (ep_num == 0) return 1u;
    uint8_t dir_in = (ep_addr & 0x80u) ? 1u : 0u;
    return (uint8_t)(ep_num * 2u + dir_in);
}

static bool usb_get_descriptor(struct xhci_controller *hc, uint8_t slot_id,
                               uint8_t desc_type, uint8_t desc_idx,
                               void *buf, uint16_t len) {
    struct xhci_usb_setup setup;
    setup.bmRequestType = 0x80u; /* Device-to-host, Standard, Device */
    setup.bRequest      = USB_REQ_GET_DESCRIPTOR;
    setup.wValue        = (uint16_t)(((uint16_t)desc_type << 8) | desc_idx);
    setup.wIndex        = 0;
    setup.wLength       = len;
    return xhci_control_transfer(hc, slot_id, &setup, buf, len, true, 500u);
}

static bool usb_set_configuration(struct xhci_controller *hc, uint8_t slot_id, uint8_t cfg) {
    struct xhci_usb_setup setup;
    setup.bmRequestType = 0x00u; /* Host-to-device, Standard, Device */
    setup.bRequest      = USB_REQ_SET_CONFIGURATION;
    setup.wValue        = cfg;
    setup.wIndex        = 0;
    setup.wLength       = 0;
    return xhci_control_transfer(hc, slot_id, &setup, NULL, 0, false, 500u);
}

static const char *speed_name(uint8_t spd) {
    switch (spd) {
    case XHCI_SPEED_LS: return "LS";
    case XHCI_SPEED_FS: return "FS";
    case XHCI_SPEED_HS: return "HS";
    case XHCI_SPEED_SS: return "SS";
    default:            return "??";
    }
}

void usb_update_diag_counts(void) {
    uint32_t kbd = 0, mouse = 0;
    usb_hid_counts(&kbd, &mouse);
    mouse_set_usb_counts(kbd, mouse);
}

bool usb_enumerate_device(struct xhci_controller *hc,
                          uint8_t root_port, uint32_t route_string,
                          uint8_t speed, uint8_t parent_hub_slot,
                          uint8_t parent_port, uint8_t depth,
                          uint8_t tt_hub_slot, uint8_t tt_port,
                          struct usb_device **out_dev) {
    if (!hc || !hc->present || depth > 4u) {
        return false;
    }

    uint8_t slot_id = xhci_enable_slot(hc);
    if (slot_id == 0) {
        kprintf("[USB] EnableSlot failed on port %u\n", root_port);
        return false;
    }

    if (!xhci_address_device(hc, slot_id, root_port, route_string,
                             speed, tt_hub_slot, tt_port)) {
        kprintf("[USB] AddressDevice failed (slot=%u port=%u route=0x%x)\n",
                slot_id, root_port, route_string);
        xhci_disable_slot(hc, slot_id);
        return false;
    }

    /* Read first 8 bytes of device descriptor to check FS bMaxPacketSize0. */
    struct usb_device_desc dd;
    memset(&dd, 0, sizeof(dd));
    if (!usb_get_descriptor(hc, slot_id, USB_DESC_DEVICE, 0, &dd, 8u)) {
        kprintf("[USB] GET_DESCRIPTOR(Device,8) failed (slot=%u)\n", slot_id);
        xhci_disable_slot(hc, slot_id);
        return false;
    }
    if (speed == XHCI_SPEED_FS && dd.bMaxPacketSize0 != 0 && dd.bMaxPacketSize0 != 8u) {
        (void)xhci_evaluate_ep0_mps(hc, slot_id, dd.bMaxPacketSize0);
    }

    if (!usb_get_descriptor(hc, slot_id, USB_DESC_DEVICE, 0, &dd, sizeof(dd))) {
        kprintf("[USB] GET_DESCRIPTOR(Device,18) failed (slot=%u)\n", slot_id);
        xhci_disable_slot(hc, slot_id);
        return false;
    }

    struct usb_config_desc cd;
    memset(&cd, 0, sizeof(cd));
    if (!usb_get_descriptor(hc, slot_id, USB_DESC_CONFIG, 0, &cd, sizeof(cd)) ||
        cd.wTotalLength < sizeof(cd)) {
        kprintf("[USB] GET_DESCRIPTOR(Config,9) failed (slot=%u)\n", slot_id);
        xhci_disable_slot(hc, slot_id);
        return false;
    }

    uint16_t cfg_len = cd.wTotalLength;
    if (cfg_len > 1024u) cfg_len = 1024u;
    uint8_t cfg_buf[1024];
    memset(cfg_buf, 0, cfg_len);
    if (!usb_get_descriptor(hc, slot_id, USB_DESC_CONFIG, 0, cfg_buf, cfg_len)) {
        kprintf("[USB] GET_DESCRIPTOR(Config,%u) failed (slot=%u)\n", cfg_len, slot_id);
        xhci_disable_slot(hc, slot_id);
        return false;
    }

    if (!usb_set_configuration(hc, slot_id, cd.bConfigurationValue)) {
        kprintf("[USB] SET_CONFIGURATION(%u) failed (slot=%u)\n",
                cd.bConfigurationValue, slot_id);
        xhci_disable_slot(hc, slot_id);
        return false;
    }

    struct usb_device *dev = alloc_usb_dev();
    if (dev == NULL) {
        xhci_disable_slot(hc, slot_id);
        return false;
    }
    dev->hc              = hc;
    dev->slot_id         = slot_id;
    dev->root_port       = root_port;
    dev->parent_hub_slot = parent_hub_slot;
    dev->parent_port     = parent_port;
    dev->depth           = depth;
    dev->speed           = speed;
    dev->route_string    = route_string;
    dev->tt_hub_slot     = tt_hub_slot;
    dev->tt_port         = tt_port;
    dev->vendor_id       = dd.idVendor;
    dev->product_id      = dd.idProduct;
    dev->dev_class       = dd.bDeviceClass;
    dev->dev_subclass    = dd.bDeviceSubClass;
    dev->dev_proto       = dd.bDeviceProtocol;
    dev->config_val      = cd.bConfigurationValue;

    kprintf("[USB] Slot %u (%s, port=%u, route=0x%x): %04x:%04x class=%02x/%02x/%02x\n",
            slot_id, speed_name(speed), root_port, route_string,
            dd.idVendor, dd.idProduct, dd.bDeviceClass, dd.bDeviceSubClass, dd.bDeviceProtocol);

    /* Parse all interfaces & endpoints (supporting composite devices like kbd+mouse). */
    struct usb_iface_info ifaces[8];
    int iface_cnt = 0;
    struct usb_iface_info *cur = NULL;
    uint16_t off = 0;
    while (off + 2u <= cfg_len) {
        uint8_t dlen  = cfg_buf[off];
        uint8_t dtype = cfg_buf[off + 1u];
        if (dlen < 2u || off + dlen > cfg_len) break;

        if (dtype == USB_DESC_INTERFACE && dlen >= sizeof(struct usb_iface_desc)) {
            const struct usb_iface_desc *id = (const struct usb_iface_desc *)(cfg_buf + off);
            if (id->bAlternateSetting == 0 && iface_cnt < 8) {
                cur = &ifaces[iface_cnt++];
                memset(cur, 0, sizeof(*cur));
                cur->number = id->bInterfaceNumber;
                cur->cls    = id->bInterfaceClass;
                cur->sub    = id->bInterfaceSubClass;
                cur->proto  = id->bInterfaceProtocol;
            } else {
                cur = NULL;
            }
        } else if (dtype == USB_DESC_ENDPOINT && dlen >= sizeof(struct usb_ep_desc) && cur != NULL) {
            const struct usb_ep_desc *ep = (const struct usb_ep_desc *)(cfg_buf + off);
            if (cur->ep_count < 4u) {
                struct usb_ep_info *ei = &cur->eps[cur->ep_count++];
                ei->addr     = ep->bEndpointAddress;
                ei->attrs    = ep->bmAttributes;
                ei->max_pkt  = ep->wMaxPacketSize;
                ei->interval = ep->bInterval;
                ei->dci      = ep_addr_to_dci(ep->bEndpointAddress);
            }
        }
        off += dlen;
    }

    for (int i = 0; i < iface_cnt; i++) {
        const struct usb_iface_info *inf = &ifaces[i];
        if (inf->cls == USB_CLASS_HUB) {
            dev->is_hub = true;
            (void)usb_hub_attach(dev, inf);
        } else if (inf->cls == USB_CLASS_HID) {
            (void)usb_hid_attach(dev, inf);
        } else if (inf->cls == USB_CLASS_MSC && inf->sub == 0x06u && inf->proto == 0x50u) {
            (void)usb_msc_attach(dev, inf);
        }
    }

    usb_update_diag_counts();
    if (out_dev) *out_dev = dev;
    return true;
}

void usb_detach_device(struct usb_device *dev) {
    if (!dev || !dev->active) return;

    kprintf("[USB] Detaching slot %u (%04x:%04x)\n",
            dev->slot_id, dev->vendor_id, dev->product_id);

    if (dev->is_hub) {
        usb_hub_detach(dev);
    }
    usb_hid_detach(dev);
    usb_msc_detach(dev);

    if (dev->hc != NULL && dev->slot_id != 0) {
        xhci_disable_slot(dev->hc, dev->slot_id);
    }
    dev->active = false;
    usb_update_diag_counts();
}

static void scan_root_port(int hc_idx, struct xhci_controller *hc, uint8_t port, bool initial) {
    if (port == 0 || port > hc->max_ports || port >= 32u) return;
    uint32_t sc = xhci_read_portsc(hc, port);
    bool connected = (sc & PORTSC_CCS) != 0;
    bool changed   = (sc & PORTSC_CSC) != 0;
    struct usb_device *existing = g_root_devs[hc_idx][port];

    if (!initial && !changed && (connected == (existing != NULL))) {
        return;
    }

    if (changed) {
        xhci_clear_port_changes(hc, port);
    }

    if (!connected) {
        if (existing != NULL) {
            g_root_devs[hc_idx][port] = NULL;
            usb_detach_device(existing);
        }
        return;
    }

    if (existing != NULL) {
        if (!changed) return;
        /* Device reconnected on same port: detach old first. */
        g_root_devs[hc_idx][port] = NULL;
        usb_detach_device(existing);
    }

    if (!initial) {
        thread_sleep_ms(50);
    }
    uint8_t speed = 0;
    if (!xhci_reset_root_port(hc, port, &speed)) {
        return;
    }
    struct usb_device *new_dev = NULL;
    if (usb_enumerate_device(hc, port, 0u, speed, 0u, 0u, 0u, 0u, 0u, &new_dev)) {
        g_root_devs[hc_idx][port] = new_dev;
    }
}

void usb_enumerate_initial(void) {
    int count = xhci_controller_count();
    if (count <= 0) return;

    memset(g_devs, 0, sizeof(g_devs));
    memset(g_root_devs, 0, sizeof(g_root_devs));

    for (int h = 0; h < count; h++) {
        struct xhci_controller *hc = xhci_get_controller(h);
        if (!hc || !hc->present) continue;
        for (uint8_t p = 1; p <= hc->max_ports; p++) {
            scan_root_port(h, hc, p, true);
        }
    }
}

static void usb_poll_thread(void *arg) {
    (void)arg;
    uint32_t tick = 0;
    for (;;) {
        int count = xhci_controller_count();
        for (int h = 0; h < count; h++) {
            struct xhci_controller *hc = xhci_get_controller(h);
            if (!hc || !hc->present) continue;
            xhci_poll_events(hc);
        }

        /* Check root hub & external hub hotplug every ~250 ms. */
        if ((tick % 50u) == 0u) {
            for (int h = 0; h < count; h++) {
                struct xhci_controller *hc = xhci_get_controller(h);
                if (!hc || !hc->present) continue;
                for (uint8_t p = 1; p <= hc->max_ports; p++) {
                    scan_root_port(h, hc, p, false);
                }
            }
            usb_hub_poll_all();
        }
        tick++;
        thread_sleep_ms(5);
    }
}

void usb_start_poll_thread(void) {
    if (g_poll_started || xhci_controller_count() <= 0) {
        return;
    }
    if (thread_create("usb_poll", usb_poll_thread, NULL) != UINT64_MAX) {
        g_poll_started = true;
    }
}

void usb_get_counts(uint32_t *xhci_cnt, uint32_t *kbd_cnt,
                    uint32_t *mouse_cnt, uint32_t *msc_cnt) {
    if (xhci_cnt) *xhci_cnt = (uint32_t)xhci_controller_count();
    uint32_t k = 0, m = 0;
    usb_hid_counts(&k, &m);
    if (kbd_cnt)   *kbd_cnt = k;
    if (mouse_cnt) *mouse_cnt = m;
    if (msc_cnt)   *msc_cnt = usb_msc_count();
}
