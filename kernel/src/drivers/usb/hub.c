#include "drivers/usb/usb.h"

#include "drivers/pit.h"
#include "lib/kprintf.h"
#include "lib/string.h"

#define USB_MAX_HUBS          8
#define USB_HUB_MAX_PORTS     15

/* Hub class requests */
#define HUB_FEAT_PORT_RESET        4u
#define HUB_FEAT_PORT_POWER        8u
#define HUB_FEAT_C_PORT_CONNECTION 16u
#define HUB_FEAT_C_PORT_ENABLE     17u
#define HUB_FEAT_C_PORT_RESET      20u

/* Hub port status bits */
#define HUB_PS_CONNECTION  (1u << 0)
#define HUB_PS_ENABLE      (1u << 1)
#define HUB_PS_LOW_SPEED   (1u << 9)
#define HUB_PS_HIGH_SPEED  (1u << 10)
#define HUB_PC_CONNECTION  (1u << 16)
#define HUB_PC_RESET       (1u << 20)

struct usb_hub_desc {
    uint8_t bDescLength;
    uint8_t bDescriptorType;
    uint8_t bNbrPorts;
    uint16_t wHubCharacteristics;
    uint8_t bPwrOn2PwrGood;
    uint8_t bHubContrCurrent;
} __attribute__((packed));

struct usb_hub_state {
    bool               used;
    struct usb_device *dev;
    uint8_t            num_ports;
    struct usb_device *children[USB_HUB_MAX_PORTS + 1];
};

static struct usb_hub_state g_hubs[USB_MAX_HUBS];

static bool hub_get_desc(struct usb_device *dev, struct usb_hub_desc *out) {
    uint8_t dtype = (dev->speed >= XHCI_SPEED_SS) ? USB_DESC_SS_HUB : USB_DESC_HUB;
    struct xhci_usb_setup setup;
    setup.bmRequestType = 0xA0u; /* Device-to-host, Class, Device */
    setup.bRequest      = USB_REQ_GET_DESCRIPTOR;
    setup.wValue        = (uint16_t)((uint16_t)dtype << 8);
    setup.wIndex        = 0;
    setup.wLength       = sizeof(*out);
    return xhci_control_transfer(dev->hc, dev->slot_id, &setup, out, sizeof(*out), true, 500u);
}

static bool hub_set_port_feature(struct usb_device *dev, uint8_t port, uint16_t feat) {
    struct xhci_usb_setup setup;
    setup.bmRequestType = 0x23u; /* Host-to-device, Class, Other (Port) */
    setup.bRequest      = USB_REQ_SET_FEATURE;
    setup.wValue        = feat;
    setup.wIndex        = port;
    setup.wLength       = 0;
    return xhci_control_transfer(dev->hc, dev->slot_id, &setup, NULL, 0, false, 500u);
}

static bool hub_clear_port_feature(struct usb_device *dev, uint8_t port, uint16_t feat) {
    struct xhci_usb_setup setup;
    setup.bmRequestType = 0x23u;
    setup.bRequest      = USB_REQ_CLEAR_FEATURE;
    setup.wValue        = feat;
    setup.wIndex        = port;
    setup.wLength       = 0;
    return xhci_control_transfer(dev->hc, dev->slot_id, &setup, NULL, 0, false, 500u);
}

static bool hub_get_port_status(struct usb_device *dev, uint8_t port, uint32_t *out_status) {
    struct xhci_usb_setup setup;
    setup.bmRequestType = 0xA3u; /* Device-to-host, Class, Other (Port) */
    setup.bRequest      = USB_REQ_GET_STATUS;
    setup.wValue        = 0;
    setup.wIndex        = port;
    setup.wLength       = 4u;
    return xhci_control_transfer(dev->hc, dev->slot_id, &setup, out_status, 4u, true, 500u);
}

static uint8_t hub_port_speed(struct usb_device *hub, uint32_t ps) {
    if (hub->speed >= XHCI_SPEED_SS) {
        return XHCI_SPEED_SS;
    }
    if (ps & HUB_PS_LOW_SPEED)  return XHCI_SPEED_LS;
    if (ps & HUB_PS_HIGH_SPEED) return XHCI_SPEED_HS;
    return XHCI_SPEED_FS;
}

static void hub_scan_port(struct usb_hub_state *h, uint8_t port, bool initial) {
    struct usb_device *hub = h->dev;
    if (!hub || !hub->active || port == 0 || port > h->num_ports) return;

    uint32_t ps = 0;
    if (!hub_get_port_status(hub, port, &ps)) {
        return;
    }

    bool connected = (ps & HUB_PS_CONNECTION) != 0;
    bool changed   = (ps & HUB_PC_CONNECTION) != 0;
    struct usb_device *child = h->children[port];

    if (!initial && !changed && (connected == (child != NULL))) {
        return;
    }
    if (changed) {
        (void)hub_clear_port_feature(hub, port, HUB_FEAT_C_PORT_CONNECTION);
    }

    if (!connected) {
        if (child != NULL) {
            h->children[port] = NULL;
            usb_detach_device(child);
        }
        return;
    }

    if (child != NULL) {
        if (!changed) return;
        h->children[port] = NULL;
        usb_detach_device(child);
    }

    /* Reset child hub port and wait for enable. */
    if (!hub_set_port_feature(hub, port, HUB_FEAT_PORT_RESET)) {
        return;
    }
    bool reset_ok = false;
    for (uint32_t i = 0; i < 40u; i++) {
        pit_delay_ms_poll(5);
        if (!hub_get_port_status(hub, port, &ps)) return;
        if (!(ps & HUB_PS_CONNECTION)) return;
        if ((ps & HUB_PC_RESET) || (ps & HUB_PS_ENABLE)) {
            reset_ok = true;
            break;
        }
    }
    if (!reset_ok) return;
    (void)hub_clear_port_feature(hub, port, HUB_FEAT_C_PORT_RESET);
    (void)hub_clear_port_feature(hub, port, HUB_FEAT_C_PORT_ENABLE);
    pit_delay_ms_poll(10);

    if (!hub_get_port_status(hub, port, &ps) || !(ps & HUB_PS_ENABLE)) {
        return;
    }

    uint8_t child_spd = hub_port_speed(hub, ps);
    uint32_t route = hub->route_string | (((uint32_t)(port & 0xFu)) << (hub->depth * 4u));
    uint8_t tt_slot = hub->tt_hub_slot;
    uint8_t tt_port = hub->tt_port;
    if (hub->speed == XHCI_SPEED_HS &&
        (child_spd == XHCI_SPEED_LS || child_spd == XHCI_SPEED_FS)) {
        tt_slot = hub->slot_id;
        tt_port = port;
    }

    struct usb_device *new_child = NULL;
    if (usb_enumerate_device(hub->hc, hub->root_port, route, child_spd,
                             hub->slot_id, port, (uint8_t)(hub->depth + 1u),
                             tt_slot, tt_port, &new_child)) {
        h->children[port] = new_child;
    }
}

bool usb_hub_attach(struct usb_device *dev, const struct usb_iface_info *iface) {
    (void)iface;
    if (!dev || dev->depth >= 4u) return false;

    int slot = -1;
    for (int i = 0; i < USB_MAX_HUBS; i++) {
        if (!g_hubs[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return false;

    struct usb_hub_desc hd;
    memset(&hd, 0, sizeof(hd));
    if (!hub_get_desc(dev, &hd) || hd.bNbrPorts == 0) {
        kprintf("[USB-HUB] GET_DESCRIPTOR(Hub) failed (slot=%u)\n", dev->slot_id);
        return false;
    }
    uint8_t nports = (hd.bNbrPorts > USB_HUB_MAX_PORTS) ? USB_HUB_MAX_PORTS : hd.bNbrPorts;
    uint8_t ttt = (uint8_t)((hd.wHubCharacteristics >> 5) & 0x03u);
    bool mtt = (dev->speed == XHCI_SPEED_HS && dev->dev_proto == 2u);

    if (!xhci_configure_hub_slot(dev->hc, dev->slot_id, nports, ttt, mtt)) {
        kprintf("[USB-HUB] Configure hub slot failed (slot=%u)\n", dev->slot_id);
        return false;
    }

    struct usb_hub_state *h = &g_hubs[slot];
    memset(h, 0, sizeof(*h));
    h->used = true;
    h->dev = dev;
    h->num_ports = nports;

    kprintf("[OK] USB Hub attached (slot=%u, %u ports, depth=%u)\n",
            dev->slot_id, nports, dev->depth);

    /* Power on all hub ports. */
    for (uint8_t p = 1; p <= nports; p++) {
        (void)hub_set_port_feature(dev, p, HUB_FEAT_PORT_POWER);
    }
    uint32_t wait_ms = (uint32_t)hd.bPwrOn2PwrGood * 2u;
    if (wait_ms < 20u) wait_ms = 20u;
    if (wait_ms > 200u) wait_ms = 200u;
    pit_delay_ms_poll(wait_ms);

    /* Scan downstream ports. */
    for (uint8_t p = 1; p <= nports; p++) {
        hub_scan_port(h, p, true);
    }
    return true;
}

void usb_hub_detach(struct usb_device *dev) {
    for (int i = 0; i < USB_MAX_HUBS; i++) {
        struct usb_hub_state *h = &g_hubs[i];
        if (!h->used || h->dev != dev) continue;
        for (uint8_t p = 1; p <= h->num_ports; p++) {
            if (h->children[p] != NULL) {
                struct usb_device *c = h->children[p];
                h->children[p] = NULL;
                usb_detach_device(c);
            }
        }
        h->used = false;
        h->dev = NULL;
    }
}

void usb_hub_poll_all(void) {
    for (int i = 0; i < USB_MAX_HUBS; i++) {
        struct usb_hub_state *h = &g_hubs[i];
        if (!h->used || !h->dev || !h->dev->active) continue;
        for (uint8_t p = 1; p <= h->num_ports; p++) {
            hub_scan_port(h, p, false);
        }
    }
}
