#include "drivers/ps2.h"

#include "arch/io.h"
#include "drivers/keyboard.h"
#include "drivers/mouse.h"
#include "drivers/pic.h"
#include "lib/kprintf.h"

#define PS2_DATA   0x60
#define PS2_STATUS 0x64
#define PS2_CMD    0x64

#define PS2_STATUS_OBF 0x01u
#define PS2_STATUS_IBF 0x02u
#define PS2_STATUS_AUX 0x20u

#define PS2_TIMEOUT_POLL 50000u /* ~50 ms with periodic io_wait() */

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

static bool ps2_mouse_write(uint8_t val) {
    if (!ps2_write_cmd(0xD4)) return false;
    if (!ps2_write_data(val)) return false;
    uint8_t ack = 0;
    if (!ps2_read_data(&ack)) return false;
    return ack == 0xFA;
}

/* IRQ1: only read hardware byte and push to static ring buffer. */
static void ps2_kbd_irq(struct interrupt_frame *frame) {
    (void)frame;
    uint8_t status = inb(PS2_STATUS);
    if (status != 0xFFu && (status & PS2_STATUS_OBF) && !(status & PS2_STATUS_AUX)) {
        uint8_t data = inb(PS2_DATA);
        kbd_handle_scancode(data);
    }
}

/* IRQ12: only read hardware byte and push to static ring buffer. */
static void ps2_mouse_irq(struct interrupt_frame *frame) {
    (void)frame;
    uint8_t status = inb(PS2_STATUS);
    if (status != 0xFFu && (status & PS2_STATUS_OBF) && (status & PS2_STATUS_AUX)) {
        uint8_t data = inb(PS2_DATA);
        mouse_handle_byte(data);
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

    /* Mouse: set defaults and enable packet streaming. */
    if (ps2_mouse_write(0xF6) && ps2_mouse_write(0xF4)) {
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
