#include "drivers/usb/usb.h"

#include "drivers/keyboard.h"
#include "drivers/mouse.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/pmm.h"
#include "uapi/input.h"

#define USB_MAX_HID 8

enum hid_kind {
    HID_NONE   = 0,
    HID_KBD    = 1,
    HID_MOUSE  = 2,
    HID_TABLET = 3
};

struct usb_hid_dev {
    bool               used;
    enum hid_kind      kind;
    struct usb_device *dev;
    uint8_t            iface_num;
    uint8_t            ep_dci;
    uint16_t           max_pkt;
    uint64_t           buf_phys;
    uint8_t           *buf_va;
    /* Keyboard state */
    uint8_t            prev_mods;
    uint8_t            prev_keys[6];
};

static struct usb_hid_dev g_hids[USB_MAX_HID];

static uint16_t hid_usage_to_keycode(uint8_t u) {
    if (u >= 0x04u && u <= 0x1Du) {
        static const uint16_t letters[26] = {
            KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
            KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R,
            KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z
        };
        return letters[u - 0x04u];
    }
    switch (u) {
    case 0x1Eu: return KEY_1;
    case 0x1Fu: return KEY_2;
    case 0x20u: return KEY_3;
    case 0x21u: return KEY_4;
    case 0x22u: return KEY_5;
    case 0x23u: return KEY_6;
    case 0x24u: return KEY_7;
    case 0x25u: return KEY_8;
    case 0x26u: return KEY_9;
    case 0x27u: return KEY_0;
    case 0x28u: return KEY_ENTER;
    case 0x29u: return KEY_ESC;
    case 0x2Au: return KEY_BACKSPACE;
    case 0x2Bu: return KEY_TAB;
    case 0x2Cu: return KEY_SPACE;
    case 0x2Du: return KEY_MINUS;
    case 0x2Eu: return KEY_EQUAL;
    case 0x2Fu: return KEY_LBRACKET;
    case 0x30u: return KEY_RBRACKET;
    case 0x31u: return KEY_BACKSLASH;
    case 0x32u: return KEY_BACKSLASH; /* Non-US # / ~ */
    case 0x33u: return KEY_SEMICOLON;
    case 0x34u: return KEY_APOSTROPHE;
    case 0x35u: return KEY_GRAVE;
    case 0x36u: return KEY_COMMA;
    case 0x37u: return KEY_DOT;
    case 0x38u: return KEY_SLASH;
    case 0x39u: return KEY_CAPS_LOCK;
    case 0x3Au: return KEY_F1;
    case 0x3Bu: return KEY_F2;
    case 0x3Cu: return KEY_F3;
    case 0x3Du: return KEY_F4;
    case 0x3Eu: return KEY_F5;
    case 0x3Fu: return KEY_F6;
    case 0x40u: return KEY_F7;
    case 0x41u: return KEY_F8;
    case 0x42u: return KEY_F9;
    case 0x43u: return KEY_F10;
    case 0x44u: return KEY_F11;
    case 0x45u: return KEY_F12;
    case 0x47u: return KEY_SCROLL_LOCK;
    case 0x49u: return KEY_INSERT;
    case 0x4Au: return KEY_HOME;
    case 0x4Bu: return KEY_PGUP;
    case 0x4Cu: return KEY_DELETE;
    case 0x4Du: return KEY_END;
    case 0x4Eu: return KEY_PGDN;
    case 0x4Fu: return KEY_RIGHT;
    case 0x50u: return KEY_LEFT;
    case 0x51u: return KEY_DOWN;
    case 0x52u: return KEY_UP;
    case 0x53u: return KEY_NUM_LOCK;
    case 0x54u: return KEY_KP_SLASH;
    case 0x55u: return KEY_KP_STAR;
    case 0x56u: return KEY_KP_MINUS;
    case 0x57u: return KEY_KP_PLUS;
    case 0x58u: return KEY_KP_ENTER;
    case 0x59u: return KEY_KP_1;
    case 0x5Au: return KEY_KP_2;
    case 0x5Bu: return KEY_KP_3;
    case 0x5Cu: return KEY_KP_4;
    case 0x5Du: return KEY_KP_5;
    case 0x5Eu: return KEY_KP_6;
    case 0x5Fu: return KEY_KP_7;
    case 0x60u: return KEY_KP_8;
    case 0x61u: return KEY_KP_9;
    case 0x62u: return KEY_KP_0;
    case 0x63u: return KEY_KP_DOT;
    case 0x64u: return KEY_INTL_BACKSLASH;
    case 0x65u: return KEY_MENU;
    case 0x85u: return KEY_ABNT_KP_DOT; /* Keypad Comma (ABNT2) */
    case 0x87u: return KEY_ABNT_SLASH;  /* International1 (ABNT2 /?) */
    default:    return KEY_NONE;
    }
}

static bool key_in_array(uint8_t val, const uint8_t arr[6]) {
    for (int i = 0; i < 6; i++) {
        if (arr[i] == val) return true;
    }
    return false;
}

static void handle_kbd_report(struct usb_hid_dev *h, const uint8_t *rpt, uint32_t len) {
    if (len < 8u) return;

    static const uint16_t mod_keys[8] = {
        KEY_LCTRL, KEY_LSHIFT, KEY_LALT, KEY_SUPER_L,
        KEY_RCTRL, KEY_RSHIFT, KEY_RALT, KEY_SUPER_R
    };

    uint8_t mods = rpt[0];
    uint8_t diff = (uint8_t)(mods ^ h->prev_mods);
    for (int b = 0; b < 8; b++) {
        if (diff & (1u << b)) {
            kbd_inject_key(mod_keys[b], (mods & (1u << b)) != 0, (uint8_t)(0xE0u + b));
        }
    }
    h->prev_mods = mods;

    /* Ignore rollover error reports (all 0x01). */
    if (rpt[2] == 0x01u) {
        return;
    }

    const uint8_t *cur = &rpt[2];
    /* Releases first */
    for (int i = 0; i < 6; i++) {
        uint8_t u = h->prev_keys[i];
        if (u != 0 && !key_in_array(u, cur)) {
            kbd_inject_key(hid_usage_to_keycode(u), false, u);
        }
    }
    /* Then presses */
    for (int i = 0; i < 6; i++) {
        uint8_t u = cur[i];
        if (u != 0 && !key_in_array(u, h->prev_keys)) {
            kbd_inject_key(hid_usage_to_keycode(u), true, u);
        }
    }
    memcpy(h->prev_keys, cur, 6);
}

static void handle_mouse_report(const uint8_t *rpt, uint32_t len) {
    if (len < 3u) return;
    uint8_t buttons = (uint8_t)(rpt[0] & 0x07u);
    int8_t dx = (int8_t)rpt[1];
    int8_t dy = (int8_t)rpt[2];
    /* USB Boot Mouse +Y is already down (screen coords). Do NOT invert! */
    mouse_inject_relative((int32_t)dx, (int32_t)dy, buttons);
}

static void handle_tablet_report(const uint8_t *rpt, uint32_t len) {
    if (len < 5u) return;
    uint8_t buttons = (uint8_t)(rpt[0] & 0x07u);
    uint16_t abs_x = (uint16_t)rpt[1] | ((uint16_t)rpt[2] << 8);
    uint16_t abs_y = (uint16_t)rpt[3] | ((uint16_t)rpt[4] << 8);
    mouse_inject_absolute(abs_x, abs_y, buttons);
}

static void hid_intr_callback(void *ctx, uint32_t cc, uint32_t remaining) {
    struct usb_hid_dev *h = (struct usb_hid_dev *)ctx;
    if (!h || !h->used || !h->dev || !h->dev->active) {
        return;
    }
    if (cc == XHCI_CC_SUCCESS || cc == XHCI_CC_SHORT_PACKET) {
        uint32_t actual = (remaining <= h->max_pkt) ? (h->max_pkt - remaining) : 0u;
        if (h->kind == HID_KBD) {
            handle_kbd_report(h, h->buf_va, actual);
        } else if (h->kind == HID_MOUSE) {
            handle_mouse_report(h->buf_va, actual);
        } else if (h->kind == HID_TABLET) {
            handle_tablet_report(h->buf_va, actual);
        }
    }
    /* Immediately re-queue next Interrupt IN TRB for continuous HID input. */
    if (cc == XHCI_CC_SUCCESS || cc == XHCI_CC_SHORT_PACKET) {
        (void)xhci_queue_intr_in(h->dev->hc, h->dev->slot_id, h->ep_dci);
    }
}

static void hid_set_boot_protocol(struct usb_device *dev, uint8_t iface_num) {
    struct xhci_usb_setup setup;
    setup.bmRequestType = 0x21u; /* Host-to-device, Class, Interface */
    setup.bRequest      = 0x0Bu; /* SET_PROTOCOL */
    setup.wValue        = 0;     /* 0 = Boot Protocol */
    setup.wIndex        = iface_num;
    setup.wLength       = 0;
    (void)xhci_control_transfer(dev->hc, dev->slot_id, &setup, NULL, 0, false, 300u);

    /* SET_IDLE(0): report only on change (best effort; some mice STALL it). */
    setup.bRequest = 0x0Au;
    setup.wValue   = 0;
    (void)xhci_control_transfer(dev->hc, dev->slot_id, &setup, NULL, 0, false, 200u);
}

bool usb_hid_attach(struct usb_device *dev, const struct usb_iface_info *iface) {
    if (!dev || !iface) return false;
    enum hid_kind kind = HID_NONE;
    if (iface->proto == 0x01u) kind = HID_KBD;
    else if (iface->proto == 0x02u) kind = HID_MOUSE;
    else if (iface->sub == 0x00u && iface->proto == 0x00u &&
             dev->vendor_id == 0x0627u && dev->product_id == 0x0001u) {
        kind = HID_TABLET;
    } else {
        return false;
    }

    const struct usb_ep_info *intr_ep = NULL;
    for (uint8_t i = 0; i < iface->ep_count; i++) {
        const struct usb_ep_info *ep = &iface->eps[i];
        if ((ep->addr & 0x80u) && (ep->attrs & 0x03u) == 0x03u) {
            intr_ep = ep;
            break;
        }
    }
    if (intr_ep == NULL) return false;

    int slot = -1;
    for (int i = 0; i < USB_MAX_HID; i++) {
        if (!g_hids[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return false;

    if (iface->sub == 0x01u) {
        hid_set_boot_protocol(dev, iface->number);
    }

    uint16_t mps = (uint16_t)(intr_ep->max_pkt & 0x7FFu);
    if (mps == 0) mps = (kind == HID_KBD || kind == HID_TABLET) ? 8u : 4u;
    if (mps > 64u) mps = 64u;

    if (!xhci_configure_endpoint(dev->hc, dev->slot_id, intr_ep->dci,
                                 XHCI_EP_INTR_IN, intr_ep->max_pkt,
                                 intr_ep->interval ? intr_ep->interval : 10u,
                                 mps)) {
        kprintf("[USB-HID] ConfigureEndpoint failed (slot=%u dci=%u)\n",
                dev->slot_id, intr_ep->dci);
        return false;
    }

    uint64_t buf_phys = pmm_alloc_page_low32_zeroed();
    if (buf_phys == 0) return false;

    struct usb_hid_dev *h = &g_hids[slot];
    memset(h, 0, sizeof(*h));
    h->used      = true;
    h->kind      = kind;
    h->dev       = dev;
    h->iface_num = iface->number;
    h->ep_dci    = intr_ep->dci;
    h->max_pkt   = mps;
    h->buf_phys  = buf_phys;
    h->buf_va    = (uint8_t *)(uintptr_t)(pmm_hhdm_offset() + buf_phys);

    (void)xhci_set_intr_handler(dev->hc, dev->slot_id, intr_ep->dci,
                                hid_intr_callback, h, buf_phys, mps);
    (void)xhci_queue_intr_in(dev->hc, dev->slot_id, intr_ep->dci);

    const char *kind_str = (kind == HID_KBD) ? "Keyboard"
                         : (kind == HID_TABLET) ? "Tablet"
                         : "Mouse";
    kprintf("[OK] USB HID %s attached (slot=%u, iface=%u, ep=0x%02x, mps=%u)\n",
            kind_str, dev->slot_id, iface->number, intr_ep->addr, mps);
    return true;
}

void usb_hid_detach(struct usb_device *dev) {
    for (int i = 0; i < USB_MAX_HID; i++) {
        struct usb_hid_dev *h = &g_hids[i];
        if (!h->used || h->dev != dev) continue;

        /* Release any keys still held on a detached keyboard so nothing gets stuck. */
        if (h->kind == HID_KBD) {
            static const uint16_t mod_keys[8] = {
                KEY_LCTRL, KEY_LSHIFT, KEY_LALT, KEY_SUPER_L,
                KEY_RCTRL, KEY_RSHIFT, KEY_RALT, KEY_SUPER_R
            };
            for (int b = 0; b < 8; b++) {
                if (h->prev_mods & (1u << b)) {
                    kbd_inject_key(mod_keys[b], false, (uint8_t)(0xE0u + b));
                }
            }
            for (int k = 0; k < 6; k++) {
                if (h->prev_keys[k] != 0) {
                    kbd_inject_key(hid_usage_to_keycode(h->prev_keys[k]), false, h->prev_keys[k]);
                }
            }
        }

        if (h->dev && h->dev->hc) {
            (void)xhci_set_intr_handler(h->dev->hc, h->dev->slot_id, h->ep_dci, NULL, NULL, 0, 0);
        }
        if (h->buf_phys != 0) {
            pmm_free_page(h->buf_phys);
        }
        h->used = false;
        h->dev = NULL;
        h->buf_phys = 0;
        h->buf_va = NULL;
    }
}

void usb_hid_counts(uint32_t *kbd_cnt, uint32_t *mouse_cnt) {
    uint32_t k = 0, m = 0;
    for (int i = 0; i < USB_MAX_HID; i++) {
        if (!g_hids[i].used) continue;
        if (g_hids[i].kind == HID_KBD) k++;
        else if (g_hids[i].kind == HID_MOUSE || g_hids[i].kind == HID_TABLET) m++;
    }
    if (kbd_cnt) *kbd_cnt = k;
    if (mouse_cnt) *mouse_cnt = m;
}
