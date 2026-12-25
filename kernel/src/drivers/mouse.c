#include "drivers/mouse.h"

#define MOUSE_QUEUE_SIZE 256u
#define MOUSE_QUEUE_MASK (MOUSE_QUEUE_SIZE - 1u)

static struct mouse_event g_queue[MOUSE_QUEUE_SIZE];
static volatile uint32_t g_head = 0;
static volatile uint32_t g_tail = 0;
static volatile uint64_t g_dropped = 0;

static int32_t g_max_w = 1024;
static int32_t g_max_h = 768;
static volatile int32_t g_x = 512;
static volatile int32_t g_y = 384;
static volatile uint8_t g_buttons = 0;

static uint8_t g_packet[3];
static uint8_t g_cycle = 0;

void mouse_init(int32_t max_w, int32_t max_h) {
    g_max_w = (max_w > 0) ? max_w : 1024;
    g_max_h = (max_h > 0) ? max_h : 768;
    g_x = g_max_w / 2;
    g_y = g_max_h / 2;
    g_buttons = 0;
    g_cycle = 0;
    g_head = 0;
    g_tail = 0;
    g_dropped = 0;
}

/* Called from IRQ12: no heap allocation, no drawing, no serial I/O. */
void mouse_handle_byte(uint8_t byte) {
    if (g_cycle == 0) {
        /* Bit 3 of byte 0 is always 1 in standard PS/2 mouse packets. */
        if ((byte & 0x08u) == 0) {
            return;
        }
        g_packet[0] = byte;
        g_cycle = 1;
        return;
    }

    g_packet[g_cycle++] = byte;
    if (g_cycle < 3) {
        return;
    }
    g_cycle = 0;

    uint8_t flags = g_packet[0];
    /* Discard overflowed packets to keep cursor position sane. */
    if (flags & 0xC0u) {
        return;
    }

    int16_t dx = (int16_t)((uint16_t)g_packet[1] | ((flags & 0x10u) ? 0xFF00u : 0x0000u));
    int16_t raw_dy = (int16_t)((uint16_t)g_packet[2] | ((flags & 0x20u) ? 0xFF00u : 0x0000u));
    int16_t dy = (int16_t)(-raw_dy); /* PS/2 +Y is up; screen +Y is down. */

    uint8_t new_btns = (uint8_t)(flags & 0x07u);
    uint8_t changed = (uint8_t)(new_btns ^ g_buttons);

    int32_t nx = g_x + dx;
    int32_t ny = g_y + dy;
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx >= g_max_w) nx = g_max_w - 1;
    if (ny >= g_max_h) ny = g_max_h - 1;

    g_x = nx;
    g_y = ny;
    g_buttons = new_btns;

    uint32_t next_head = (g_head + 1u) & MOUSE_QUEUE_MASK;
    if (next_head == g_tail) {
        g_dropped++;
        return;
    }

    g_queue[g_head].x = nx;
    g_queue[g_head].y = ny;
    g_queue[g_head].dx = dx;
    g_queue[g_head].dy = dy;
    g_queue[g_head].buttons = new_btns;
    g_queue[g_head].changed = changed;
    g_head = next_head;
}

bool mouse_pop_event(struct mouse_event *out) {
    if (g_tail == g_head) {
        return false;
    }
    *out = g_queue[g_tail];
    g_tail = (g_tail + 1u) & MOUSE_QUEUE_MASK;
    return true;
}

int32_t mouse_x(void) { return g_x; }
int32_t mouse_y(void) { return g_y; }
uint8_t mouse_buttons(void) { return g_buttons; }
uint64_t mouse_dropped_events(void) { return g_dropped; }
