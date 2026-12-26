#include "drivers/ps2.h"

#include "arch/io.h"
#include "drivers/keyboard.h"
#include "drivers/mouse.h"
#include "drivers/pic.h"
#include "lib/kprintf.h"

#define PS2_DATA           0x60
#define PS2_STATUS         0x64
#define PS2_CMD            0x64

#define PS2_STATUS_OBF     (1u << 0)
#define PS2_STATUS_IBF     (1u << 1)
#define PS2_STATUS_AUX     (1u << 5)
#define PS2_STATUS_TIMEOUT (1u << 6)
#define PS2_STATUS_PARITY  (1u << 7)

#define PS2_TIMEOUT_POLL   50000u /* ~50 ms with periodic io_wait() */
#define PS2_IRQ_DRAIN_MAX  16u

static bool g_ctrl_present  = false;
static bool g_kbd_present   = false;
static bool g_mouse_present = false;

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

static bool ps2_mouse_configure(void) {
    /* Stop streaming while reconfiguring so packet bytes aren't mixed with ACKs. */
    (void)ps2_mouse_write_expect_ack(0xF5u);
    ps2_flush();

    if (!ps2_mouse_write_expect_ack(0xF6u)) {
        return false;
    }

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
    uint8_t pkt_sz = (dev_id == 0x03u || dev_id == 0x04u) ? 4u : 3u;
    mouse_set_packet_size(pkt_sz, dev_id);

    if (!ps2_mouse_write_expect_ack(0xF4u)) {
        return false;
    }

    kprintf("[PS2] Mouse configured: id=0x%02x pkt_size=%u bytes\n", dev_id, pkt_sz);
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

    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags) : : "memory");
    ps2_flush();
    mouse_reset_parser();
    (void)ps2_mouse_write_expect_ack(0xF6u);
    (void)ps2_mouse_write_expect_ack(0xF4u);
    ps2_flush();
    if (rflags & (1ULL << 9)) {
        __asm__ volatile("sti" : : : "memory");
    }
    kprintf("[PS2] Touchpad/mouse reset detected; re-enabled streaming\n");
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
