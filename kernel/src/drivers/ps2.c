#include "drivers/ps2.h"

#include "arch/io.h"
#include "drivers/keyboard.h"
#include "drivers/mouse.h"
#include "drivers/pic.h"
#include "drivers/pit.h"
#include "lib/kprintf.h"

#define PS2_DATA           0x60
#define PS2_STATUS         0x64
#define PS2_CMD            0x64

#define PS2_STATUS_OBF     (1u << 0)
#define PS2_STATUS_IBF     (1u << 1)
#define PS2_STATUS_AUX     (1u << 5)
#define PS2_STATUS_TIMEOUT (1u << 6)
#define PS2_STATUS_PARITY  (1u << 7)

#define PS2_TIMEOUT_POLL      50000u /* ~50 ms with periodic io_wait() */
#define PS2_IRQ_DRAIN_MAX     16u
#define PS2_REENABLE_COOLDOWN 3000ULL

static bool g_ctrl_present  = false;
static bool g_kbd_present   = false;
static bool g_mouse_present = false;
static uint64_t g_last_reenable_ms = 0;

static bool ps2_wait_write(void) {
    for (uint32_t i = 0; i < PS2_TIMEOUT_POLL; i++) {
        uint8_t st = inb(PS2_STATUS);
        if (st == 0xFFu) return false;
        if ((st & PS2_STATUS_IBF) == 0) {
            return true;
        }
        io_wait();
    }
    return false;
}

static bool ps2_wait_read(void) {
    for (uint32_t i = 0; i < PS2_TIMEOUT_POLL; i++) {
        uint8_t st = inb(PS2_STATUS);
        if (st == 0xFFu) return false;
        if ((st & PS2_STATUS_OBF) != 0) {
            return true;
        }
        io_wait();
    }
    return false;
}

static bool ps2_wait_read_aux(uint8_t *out) {
    for (uint32_t tries = 0; tries < 8u; tries++) {
        if (!ps2_wait_read()) return false;
        uint8_t st = inb(PS2_STATUS);
        uint8_t val = inb(PS2_DATA);
        if (st == 0xFFu) return false;
        if (st & (PS2_STATUS_TIMEOUT | PS2_STATUS_PARITY)) {
            continue;
        }
        if (st & PS2_STATUS_AUX) {
            *out = val;
            return true;
        }
        /* Stray keyboard byte while waiting for mouse ACK/ID: ignore during init. */
    }
    return false;
}

static void ps2_flush(void) {
    for (uint32_t i = 0; i < 64u; i++) {
        uint8_t st = inb(PS2_STATUS);
        if (st == 0xFFu || (st & PS2_STATUS_OBF) == 0) {
            break;
        }
        (void)inb(PS2_DATA);
        io_wait();
    }
}

static bool ps2_write_cmd(uint8_t cmd) {
    if (!ps2_wait_write()) return false;
    outb(PS2_CMD, cmd);
    return true;
}

static bool ps2_write_data(uint8_t val) {
    if (!ps2_wait_write()) return false;
    outb(PS2_DATA, val);
    return true;
}

static bool ps2_read_data(uint8_t *out) {
    if (!ps2_wait_read()) return false;
    *out = inb(PS2_DATA);
    return true;
}

static bool ps2_wait_read_aux_long(uint8_t *out, uint32_t rounds) {
    for (uint32_t r = 0; r < rounds; r++) {
        if (ps2_wait_read_aux(out)) {
            return true;
        }
    }
    return false;
}

static bool ps2_mouse_write_expect_ack(uint8_t val) {
    if (!ps2_write_cmd(0xD4)) return false;
    if (!ps2_write_data(val)) return false;
    for (uint32_t tries = 0; tries < 4u; tries++) {
        uint8_t resp = 0;
        if (!ps2_wait_read_aux(&resp)) return false;
        if (resp == 0xFAu) return true;
        if (resp == 0xFEu) return false; /* Resend / error */
    }
    return false;
}

static bool ps2_mouse_read_status(uint8_t out[3]) {
    if (!ps2_mouse_write_expect_ack(0xE9u)) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        if (!ps2_wait_read_aux(&out[i])) {
            return false;
        }
    }
    return true;
}

/* Standard Synaptics nibble-encoded 0xE8 command sequence. */
static bool ps2_mouse_special_cmd(uint8_t arg) {
    for (int shift = 6; shift >= 0; shift -= 2) {
        uint8_t crumb = (uint8_t)((arg >> shift) & 0x03u);
        if (!ps2_mouse_write_expect_ack(0xE8u)) return false;
        if (!ps2_mouse_write_expect_ack(crumb)) return false;
    }
    return true;
}

/* Reset ONLY the AUX (port 2) mouse/touchpad; keyboard port 1 is untouched. */
static bool ps2_mouse_reset_aux(void) {
    if (!ps2_write_cmd(0xD4u)) return false;
    if (!ps2_write_data(0xFFu)) return false;

    uint8_t ack = 0;
    bool got_ack = false;
    for (uint32_t tries = 0; tries < 4u; tries++) {
        if (!ps2_wait_read_aux_long(&ack, 4u)) break;
        if (ack == 0xFAu) {
            got_ack = true;
            break;
        }
        if (ack == 0xFEu || ack == 0xFCu) {
            kprintf("[WARN] PS/2 AUX reset rejected (resp=0x%02x)\n", ack);
            return false;
        }
    }
    if (!got_ack) {
        kprintf("[WARN] PS/2 AUX reset ACK timed out\n");
        return false;
    }

    uint8_t bat = 0;
    if (!ps2_wait_read_aux_long(&bat, 12u)) {
        kprintf("[WARN] PS/2 AUX reset BAT timed out\n");
        return false;
    }
    if (bat != 0xAAu) {
        kprintf("[WARN] PS/2 AUX reset BAT failed (0x%02x)\n", bat);
        return false;
    }

    uint8_t id = 0;
    (void)ps2_wait_read_aux_long(&id, 4u);
    kprintf("[PS2] AUX reset OK (BAT=0x%02x, ID=0x%02x)\n", bat, id);
    return true;
}

static bool ps2_probe_touchpad(uint8_t *out_type, uint8_t out_info[3], char out_name[32]) {
    uint8_t info[3] = { 0, 0, 0 };

    /* 1. Synaptics probe: E8 00 x4, E9 -> info[1] == 0x47. */
    if (ps2_mouse_special_cmd(0x00u) && ps2_mouse_read_status(info) && info[1] == 0x47u) {
        *out_type = INPUT_TP_SYNAPTICS;
        out_info[0] = info[0]; out_info[1] = info[1]; out_info[2] = info[2];
        ksnprintf(out_name, 32, "Synaptics (%02X.%02X.%02X)", info[0], info[1], info[2]);
        /* Force Synaptics relative mode: mode byte 0x40 (Abs=0, HighRate=1). */
        if (ps2_mouse_special_cmd(0x40u) && ps2_mouse_write_expect_ack(0xF3u)) {
            (void)ps2_mouse_write_expect_ack(0x14u);
        }
        kprintf("[PS2] Touchpad detected: %s -> forced relative mode (0x40)\n", out_name);
        return true;
    }

    /* 2. Elantech probe: E8 00, E6, E6, E6, E9 -> info[0] == 0x3C, info[1] in {02,03,04}. */
    if (ps2_mouse_write_expect_ack(0xE8u) && ps2_mouse_write_expect_ack(0x00u) &&
        ps2_mouse_write_expect_ack(0xE6u) && ps2_mouse_write_expect_ack(0xE6u) &&
        ps2_mouse_write_expect_ack(0xE6u) && ps2_mouse_read_status(info) &&
        info[0] == 0x3Cu && (info[1] == 0x02u || info[1] == 0x03u || info[1] == 0x04u)) {
        *out_type = INPUT_TP_ELANTECH;
        out_info[0] = info[0]; out_info[1] = info[1]; out_info[2] = info[2];
        ksnprintf(out_name, 32, "Elantech (%02X.%02X.%02X)", info[0], info[1], info[2]);
        (void)ps2_mouse_write_expect_ack(0xE6u);
        kprintf("[PS2] Touchpad detected: %s -> keeping standard PS/2 relative mode\n", out_name);
        return true;
    }

    /* 3. ALPS probe: E7, E7, E7, E9 -> info[0] in {73,63,52,33}. */
    if (ps2_mouse_write_expect_ack(0xE7u) && ps2_mouse_write_expect_ack(0xE7u) &&
        ps2_mouse_write_expect_ack(0xE7u) && ps2_mouse_read_status(info) &&
        (info[0] == 0x73u || info[0] == 0x63u || info[0] == 0x52u || info[0] == 0x33u) &&
        (info[1] == 0x00u || info[1] == 0x02u || info[1] == 0x03u)) {
        *out_type = INPUT_TP_ALPS;
        out_info[0] = info[0]; out_info[1] = info[1]; out_info[2] = info[2];
        ksnprintf(out_name, 32, "ALPS (%02X.%02X.%02X)", info[0], info[1], info[2]);
        (void)ps2_mouse_write_expect_ack(0xE6u);
        kprintf("[PS2] Touchpad detected: %s -> keeping standard PS/2 relative mode\n", out_name);
        return true;
    }

    /* Fallback: restore 1:1 scaling. */
    (void)ps2_mouse_write_expect_ack(0xE6u);
    *out_type = INPUT_TP_UNKNOWN;
    out_info[0] = info[0]; out_info[1] = info[1]; out_info[2] = info[2];
    ksnprintf(out_name, 32, "Standard PS/2");
    return false;
}

static bool ps2_mouse_configure(void) {
    /* Stop streaming while reconfiguring so packet bytes aren't mixed with ACKs. */
    (void)ps2_mouse_write_expect_ack(0xF5u);
    ps2_flush();

    /* Reset ONLY AUX device to kick stuck touchpads out of vendor 6-byte absolute mode. */
    (void)ps2_mouse_reset_aux();
    ps2_flush();

    uint8_t tp_type = INPUT_TP_UNKNOWN;
    uint8_t tp_info[3] = { 0, 0, 0 };
    char tp_name[32] = "Standard PS/2";
    bool tp_identified = ps2_probe_touchpad(&tp_type, tp_info, tp_name);
    ps2_flush();

    if (!ps2_mouse_write_expect_ack(0xF6u)) {
        return false;
    }
    (void)ps2_mouse_write_expect_ack(0xE6u); /* Ensure 1:1 scaling */

    /* Set sample rate to 100 reports/sec. */
    if (ps2_mouse_write_expect_ack(0xF3u)) {
        (void)ps2_mouse_write_expect_ack(100u);
    }

    /* Query device ID to detect 3-byte standard (0x00) vs 4-byte IntelliMouse (0x03/0x04). */
    uint8_t dev_id = 0x00u;
    if (ps2_mouse_write_expect_ack(0xF2u)) {
        uint8_t id_byte = 0;
        if (ps2_wait_read_aux(&id_byte)) {
            dev_id = id_byte;
        }
    }
    if (!tp_identified && (dev_id == 0x03u || dev_id == 0x04u)) {
        tp_type = INPUT_TP_INTELLIMOUSE;
        ksnprintf(tp_name, sizeof(tp_name), "IntelliMouse (0x%02X)", dev_id);
    }

    uint8_t pkt_sz = (dev_id == 0x03u || dev_id == 0x04u) ? 4u : 3u;
    mouse_set_packet_size(pkt_sz, dev_id);
    mouse_set_touchpad_info(tp_type, tp_info, tp_name);

    if (!ps2_mouse_write_expect_ack(0xF4u)) {
        return false;
    }

    kprintf("[PS2] Mouse configured: %s id=0x%02x pkt_size=%u bytes\n", tp_name, dev_id, pkt_sz);
    return true;
}

/* Shared OBF drain loop for both IRQ1 and IRQ12: strictly route by AUX bit. */
static void ps2_drain_irq(bool from_mouse_irq) {
    for (uint32_t i = 0; i < PS2_IRQ_DRAIN_MAX; i++) {
        uint8_t status = inb(PS2_STATUS);
        if (status == 0xFFu || (status & PS2_STATUS_OBF) == 0) {
            break;
        }
        uint8_t data = inb(PS2_DATA);
        if (status & (PS2_STATUS_TIMEOUT | PS2_STATUS_PARITY)) {
            mouse_record_status_error(status, data);
            continue;
        }
        bool is_aux = (status & PS2_STATUS_AUX) != 0;
        if (is_aux != from_mouse_irq) {
            mouse_record_non_aux();
        }
        if (is_aux) {
            mouse_handle_byte(data);
        } else {
            kbd_handle_scancode(data);
        }
    }
}

static void ps2_kbd_irq(struct interrupt_frame *frame) {
    (void)frame;
    ps2_drain_irq(false);
}

static void ps2_mouse_irq(struct interrupt_frame *frame) {
    (void)frame;
    ps2_drain_irq(true);
}

void ps2_poll_service(void) {
    if (!g_ctrl_present || !g_mouse_present) {
        return;
    }
    if (!mouse_consume_needs_reenable()) {
        return;
    }

    uint64_t now = pit_uptime_ms();
    if (g_last_reenable_ms != 0 && (now - g_last_reenable_ms) < PS2_REENABLE_COOLDOWN) {
        return;
    }
    g_last_reenable_ms = now;

    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags) : : "memory");
    ps2_flush();
    mouse_reset_parser();
    bool ok = ps2_mouse_configure();
    ps2_flush();
    if (rflags & (1ULL << 9)) {
        __asm__ volatile("sti" : : : "memory");
    }
    if (ok) {
        kprintf("[PS2] Touchpad/mouse recovery complete\n");
    } else {
        kprintf("[WARN] Touchpad/mouse recovery failed; will retry after cooldown\n");
    }
}

void ps2_init(int32_t screen_w, int32_t screen_h) {
    kbd_init();
    mouse_init(screen_w, screen_h);
    g_ctrl_present  = false;
    g_kbd_present   = false;
    g_mouse_present = false;

    /* Detect floating bus (no 8042 PS/2 controller present). */
    if (inb(PS2_STATUS) == 0xFFu) {
        kprintf("[WARN] PS/2 controller not detected (status=0xFF); skipping PS/2 init\n");
        return;
    }
    g_ctrl_present = true;

    /* Avoid destructive 0xAA/0xFF resets that break BIOS Legacy USB keyboard emulation. */
    (void)ps2_write_cmd(0xAD); /* disable port 1 */
    (void)ps2_write_cmd(0xA7); /* disable port 2 */
    ps2_flush();

    uint8_t config = 0;
    bool have_cfg = (ps2_write_cmd(0x20) && ps2_read_data(&config));
    if (have_cfg) {
        config &= (uint8_t)~((1u << 0) | (1u << 1) | (1u << 4) | (1u << 5));
        config |= (1u << 6); /* Set 1 translation */
        (void)ps2_write_cmd(0x60);
        (void)ps2_write_data(config);
    } else {
        kprintf("[WARN] PS/2 config read timed out; continuing carefully\n");
    }

    (void)ps2_write_cmd(0xAE); /* enable port 1 (keyboard) */
    (void)ps2_write_cmd(0xA8); /* enable port 2 (mouse) */
    ps2_flush();

    /* Keyboard: enable scanning with timeout (USB legacy emulation may ignore 0xF4). */
    if (ps2_write_data(0xF4)) {
        uint8_t ack = 0;
        if (ps2_read_data(&ack)) {
            g_kbd_present = true;
        } else {
            kprintf("[WARN] PS/2 keyboard ACK timeout (USB legacy or missing); keeping IRQ1 active\n");
        }
    } else {
        kprintf("[WARN] PS/2 keyboard write timed out; keeping IRQ1 active\n");
    }

    /* Mouse: disable streaming, set defaults, set sample rate 100, detect ID, enable streaming. */
    if (ps2_mouse_configure()) {
        g_mouse_present = true;
    } else {
        kprintf("[WARN] PS/2 mouse timed out / not present; leaving IRQ12 masked\n");
    }

    ps2_flush();

    if (ps2_write_cmd(0x20) && ps2_read_data(&config)) {
        config |= (uint8_t)((1u << 0) | (1u << 6));
        config &= (uint8_t)~(1u << 4);
        if (g_mouse_present) {
            config |= (1u << 1);
            config &= (uint8_t)~(1u << 5);
        } else {
            config &= (uint8_t)~(1u << 1);
            config |= (1u << 5);
        }
        (void)ps2_write_cmd(0x60);
        (void)ps2_write_data(config);
    }

    pic_register_irq(1, ps2_kbd_irq);
    pic_unmask_irq(1);
    if (g_mouse_present) {
        pic_register_irq(12, ps2_mouse_irq);
        pic_unmask_irq(12);
    }
}

bool ps2_ctrl_present(void)  { return g_ctrl_present; }
bool ps2_kbd_present(void)   { return g_kbd_present; }
bool ps2_mouse_present(void) { return g_mouse_present; }
