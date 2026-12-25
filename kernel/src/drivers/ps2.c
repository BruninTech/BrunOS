#include "drivers/ps2.h"

#include "arch/io.h"
#include "drivers/keyboard.h"
#include "drivers/mouse.h"
#include "drivers/pic.h"

#define PS2_DATA   0x60
#define PS2_STATUS 0x64
#define PS2_CMD    0x64

#define PS2_STATUS_OBF 0x01u
#define PS2_STATUS_IBF 0x02u
#define PS2_STATUS_AUX 0x20u

#define PS2_TIMEOUT 100000u

static bool g_mouse_present = false;

static bool ps2_wait_write(void) {
    for (uint32_t i = 0; i < PS2_TIMEOUT; i++) {
        if ((inb(PS2_STATUS) & PS2_STATUS_IBF) == 0) {
            return true;
        }
        __asm__ volatile("pause");
    }
    return false;
}

static bool ps2_wait_read(void) {
    for (uint32_t i = 0; i < PS2_TIMEOUT; i++) {
        if ((inb(PS2_STATUS) & PS2_STATUS_OBF) != 0) {
            return true;
        }
        __asm__ volatile("pause");
    }
    return false;
}

static void ps2_flush(void) {
    for (uint32_t i = 0; i < 64u; i++) {
        if ((inb(PS2_STATUS) & PS2_STATUS_OBF) == 0) {
            break;
        }
        (void)inb(PS2_DATA);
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
    if ((status & PS2_STATUS_OBF) && !(status & PS2_STATUS_AUX)) {
        uint8_t data = inb(PS2_DATA);
        kbd_handle_scancode(data);
    }
}

/* IRQ12: only read hardware byte and push to static ring buffer. */
static void ps2_mouse_irq(struct interrupt_frame *frame) {
    (void)frame;
    uint8_t status = inb(PS2_STATUS);
    if ((status & PS2_STATUS_OBF) && (status & PS2_STATUS_AUX)) {
        uint8_t data = inb(PS2_DATA);
        mouse_handle_byte(data);
    }
}

void ps2_init(int32_t screen_w, int32_t screen_h) {
    kbd_init();
    mouse_init(screen_w, screen_h);
    g_mouse_present = false;

    /* Disable both PS/2 ports while reconfiguring. */
    ps2_write_cmd(0xAD);
    ps2_write_cmd(0xA7);
    ps2_flush();

    /* Read controller configuration byte. */
    uint8_t config = 0;
    if (ps2_write_cmd(0x20) && ps2_read_data(&config)) {
        /* Disable IRQs during init; keep Set 1 translation (bit 6). */
        config &= (uint8_t)~((1u << 0) | (1u << 1) | (1u << 4) | (1u << 5));
        config |= (1u << 6);
        ps2_write_cmd(0x60);
        ps2_write_data(config);
    }

    /* Enable port 1 (keyboard) and port 2 (mouse). */
    ps2_write_cmd(0xAE);
    ps2_write_cmd(0xA8);
    ps2_flush();

    /* Keyboard: enable scanning. */
    if (ps2_write_data(0xF4)) {
        uint8_t ack = 0;
        (void)ps2_read_data(&ack);
    }

    /* Mouse: set defaults and enable packet streaming. */
    if (ps2_mouse_write(0xF6) && ps2_mouse_write(0xF4)) {
        g_mouse_present = true;
    }

    ps2_flush();

    /* Enable IRQ1 (bit 0) and IRQ12 (bit 1) in controller config byte. */
    if (ps2_write_cmd(0x20) && ps2_read_data(&config)) {
        config |= (uint8_t)((1u << 0) | (1u << 1) | (1u << 6));
        config &= (uint8_t)~((1u << 4) | (1u << 5));
        ps2_write_cmd(0x60);
        ps2_write_data(config);
    }

    pic_register_irq(1, ps2_kbd_irq);
    pic_register_irq(12, ps2_mouse_irq);
    pic_unmask_irq(1);
    pic_unmask_irq(12);
}

bool ps2_mouse_present(void) {
    return g_mouse_present;
}
