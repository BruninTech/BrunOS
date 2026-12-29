#include "drivers/mouse.h"

#include "drivers/pit.h"
#include "drivers/ps2.h"
#include "lib/string.h"

#define MOUSE_QUEUE_SIZE 256u
#define MOUSE_QUEUE_MASK (MOUSE_QUEUE_SIZE - 1u)
#define MOUSE_SYNC_GAP_MS 25ULL

static struct mouse_event g_queue[MOUSE_QUEUE_SIZE];
static volatile uint32_t g_head = 0;
static volatile uint32_t g_tail = 0;
static volatile uint64_t g_dropped = 0;

static int32_t g_max_w = 1024;
static int32_t g_max_h = 768;
static volatile int32_t g_x = 512;
static volatile int32_t g_y = 384;
static volatile uint8_t g_buttons = 0;

static uint8_t  g_packet[4];
static uint8_t  g_pkt_size = 3;
static uint8_t  g_mouse_id = 0;
static uint8_t  g_cycle = 0;
static uint8_t  g_tp_type = INPUT_TP_UNKNOWN;
static uint8_t  g_tp_info[3] = { 0, 0, 0 };
static char     g_tp_name[32] = "Standard PS/2";
static bool     g_expect_bat_id = false;
static volatile bool g_needs_reenable = false;
static uint64_t g_last_byte_ms = 0;
static uint8_t  g_sync_good_needed = 0;
static uint32_t g_consec_errors = 0;

/* Diagnostics ring buffer & counters (no heap allocation in IRQ). */
static struct brunos_raw_pkt g_raw_pkts[INPUT_DIAG_MAX_PKTS];
static uint32_t g_raw_head = 0;
static uint32_t g_raw_count = 0;

static volatile uint64_t g_total_bytes = 0;
static volatile uint64_t g_ps2_valid_packets = 0;
static volatile uint64_t g_usb_packets = 0;
static volatile uint64_t g_quarantine_drops = 0;
static volatile uint64_t g_resync_count = 0;
static volatile uint64_t g_overflow_count = 0;
static volatile uint64_t g_status_err_count = 0;
static volatile uint64_t g_non_aux_count = 0;
static volatile uint64_t g_bat_reset_count = 0;
static volatile uint64_t g_ack_discard_count = 0;

static volatile uint32_t g_usb_kbd_count = 0;
static volatile uint32_t g_usb_mouse_count = 0;

static void note_ps2_error(void) {
    g_sync_good_needed = 3u;
    g_consec_errors++;
    if (g_consec_errors >= 16u) {
        g_needs_reenable = true;
        g_consec_errors = 0u;
    }
}

static void record_raw_pkt(uint64_t ts_ms, uint8_t len, const uint8_t *bytes,
                           uint8_t valid, uint8_t err_flags, int16_t dx, int16_t dy) {
    struct brunos_raw_pkt *p = &g_raw_pkts[g_raw_head];
    p->ts_ms = ts_ms;
    p->len = (len > 4u) ? 4u : len;
    p->bytes[0] = (len > 0) ? bytes[0] : 0;
    p->bytes[1] = (len > 1) ? bytes[1] : 0;
    p->bytes[2] = (len > 2) ? bytes[2] : 0;
    p->bytes[3] = (len > 3) ? bytes[3] : 0;
    p->valid = valid;
    p->err_flags = err_flags;
    p->dx = dx;
    p->dy = dy;

    g_raw_head = (g_raw_head + 1u) % INPUT_DIAG_MAX_PKTS;
    if (g_raw_count < INPUT_DIAG_MAX_PKTS) {
        g_raw_count++;
    }
}

static void push_event(int32_t dx, int32_t dy, uint8_t new_btns) {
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

    if (dx > 32767) dx = 32767;
    if (dx < -32768) dx = -32768;
    if (dy > 32767) dy = 32767;
    if (dy < -32768) dy = -32768;

    g_queue[g_head].x = nx;
    g_queue[g_head].y = ny;
    g_queue[g_head].dx = (int16_t)dx;
    g_queue[g_head].dy = (int16_t)dy;
    g_queue[g_head].buttons = new_btns;
    g_queue[g_head].changed = changed;
    g_head = next_head;
}

void mouse_init(int32_t max_w, int32_t max_h) {
    g_max_w = (max_w > 0) ? max_w : 1024;
    g_max_h = (max_h > 0) ? max_h : 768;
    g_x = g_max_w / 2;
    g_y = g_max_h / 2;
    g_buttons = 0;
    g_pkt_size = 3;
    g_mouse_id = 0;
    g_cycle = 0;
    g_tp_type = INPUT_TP_UNKNOWN;
    g_tp_info[0] = 0; g_tp_info[1] = 0; g_tp_info[2] = 0;
    strncpy(g_tp_name, "Standard PS/2", sizeof(g_tp_name) - 1);
    g_tp_name[sizeof(g_tp_name) - 1] = '\0';
    g_expect_bat_id = false;
    g_needs_reenable = false;
    g_last_byte_ms = 0;
    g_sync_good_needed = 0;
    g_consec_errors = 0;
    g_head = 0;
    g_tail = 0;
    g_dropped = 0;
    mouse_reset_diag();
}

void mouse_set_packet_size(uint8_t pkt_size, uint8_t mouse_id) {
    g_pkt_size = (pkt_size == 4u) ? 4u : 3u;
    g_mouse_id = mouse_id;
    g_cycle = 0;
    g_expect_bat_id = false;
}

void mouse_set_touchpad_info(uint8_t type, const uint8_t info[3], const char *name) {
    g_tp_type = type;
    if (info != NULL) {
        g_tp_info[0] = info[0];
        g_tp_info[1] = info[1];
        g_tp_info[2] = info[2];
    } else {
        g_tp_info[0] = 0; g_tp_info[1] = 0; g_tp_info[2] = 0;
    }
    if (name != NULL && name[0] != '\0') {
        strncpy(g_tp_name, name, sizeof(g_tp_name) - 1);
        g_tp_name[sizeof(g_tp_name) - 1] = '\0';
    }
}

void mouse_reset_parser(void) {
    g_cycle = 0;
    g_expect_bat_id = false;
    g_last_byte_ms = 0;
    g_sync_good_needed = 0;
    g_consec_errors = 0;
}

void mouse_reset_diag(void) {
    g_raw_head = 0;
    g_raw_count = 0;
    g_total_bytes = 0;
    g_ps2_valid_packets = 0;
    g_usb_packets = 0;
    g_quarantine_drops = 0;
    g_resync_count = 0;
    g_overflow_count = 0;
    g_status_err_count = 0;
    g_non_aux_count = 0;
    g_bat_reset_count = 0;
    g_ack_discard_count = 0;
    g_dropped = 0;
    memset(g_raw_pkts, 0, sizeof(g_raw_pkts));
}

void mouse_record_status_error(uint8_t status, uint8_t data) {
    g_status_err_count++;
    g_cycle = 0;
    g_expect_bat_id = false;
    note_ps2_error();
    uint8_t b[2] = { status, data };
    record_raw_pkt(pit_uptime_ms(), 2, b, 0, INPUT_PKT_ERR_STATUS, 0, 0);
}

void mouse_record_non_aux(void) {
    g_non_aux_count++;
}

bool mouse_consume_needs_reenable(void) {
    if (!g_needs_reenable) {
        return false;
    }
    g_needs_reenable = false;
    return true;
}

void mouse_set_usb_counts(uint32_t usb_kbd, uint32_t usb_mouse) {
    g_usb_kbd_count = usb_kbd;
    g_usb_mouse_count = usb_mouse;
}

/* Called from PS/2 IRQ: no heap allocation, no drawing, no serial I/O. */
void mouse_handle_byte(uint8_t byte) {
    uint64_t now = pit_uptime_ms();
    g_total_bytes++;

    /* Inter-byte gap timeout: drop stalled partial packet and resync cleanly. */
    if ((g_cycle > 0 || g_expect_bat_id) && g_last_byte_ms != 0 &&
        (now - g_last_byte_ms) > MOUSE_SYNC_GAP_MS) {
        g_resync_count++;
        note_ps2_error();
        uint8_t saved[4] = { g_packet[0], g_packet[1], g_packet[2], g_packet[3] };
        record_raw_pkt(now, g_cycle > 0 ? g_cycle : 1, saved, 0, INPUT_PKT_ERR_RESYNC, 0, 0);
        g_cycle = 0;
        g_expect_bat_id = false;
    }
    g_last_byte_ms = now;

    /* Handle PS/2 touchpad/mouse BAT self-test completion: 0xAA followed by 0x00. */
    if (g_expect_bat_id) {
        g_expect_bat_id = false;
        if (byte == 0x00u) {
            uint8_t bat[2] = { 0xAAu, 0x00u };
            g_bat_reset_count++;
            g_needs_reenable = true;
            g_cycle = 0;
            note_ps2_error();
            record_raw_pkt(now, 2, bat, 0, INPUT_PKT_ERR_BAT, 0, 0);
            return;
        }
        /* Not a BAT sequence; fall through and process as byte 0. */
    }

    if (g_cycle == 0) {
        if (byte == 0xFAu) {
            /* Unexpected ACK byte from device (never a valid packet header). */
            g_ack_discard_count++;
            note_ps2_error();
            record_raw_pkt(now, 1, &byte, 0, INPUT_PKT_ERR_ACK, 0, 0);
            return;
        }
        if (byte == 0xAAu) {
            /* 0xAA has Y-overflow (bit 7) set, so it can never be a valid byte 0. */
            g_expect_bat_id = true;
            return;
        }
        /* Bit 3 of byte 0 is always 1 in standard 3-byte and 4-byte PS/2 packets. */
        if ((byte & 0x08u) == 0) {
            g_resync_count++;
            note_ps2_error();
            record_raw_pkt(now, 1, &byte, 0, INPUT_PKT_ERR_RESYNC, 0, 0);
            return;
        }
        g_packet[0] = byte;
        g_cycle = 1;
        return;
    }

    g_packet[g_cycle++] = byte;
    if (g_cycle < g_pkt_size) {
        return;
    }

    uint8_t pkt_len = g_pkt_size;
    g_cycle = 0;

    uint8_t flags = g_packet[0];
    /* Discard overflowed packets so corrupted counters never jump the cursor. */
    if (flags & 0xC0u) {
        g_overflow_count++;
        note_ps2_error();
        record_raw_pkt(now, pkt_len, g_packet, 0, INPUT_PKT_ERR_OVERFLOW, 0, 0);
        return;
    }

    int16_t dx = (int16_t)((uint16_t)g_packet[1] | ((flags & 0x10u) ? 0xFF00u : 0x0000u));
    int16_t raw_dy = (int16_t)((uint16_t)g_packet[2] | ((flags & 0x20u) ? 0xFF00u : 0x0000u));
    int16_t dy = (int16_t)(-raw_dy); /* PS/2 +Y is up; screen +Y is down. */

    /* Extra sanity guard against classic desynced -256 spikes. */
    if (dx == -256 || raw_dy == -256) {
        g_resync_count++;
        note_ps2_error();
        record_raw_pkt(now, pkt_len, g_packet, 0, INPUT_PKT_ERR_SANITY, dx, dy);
        return;
    }

    /* Post-error quarantine: require 3 consecutive clean packets before moving/clicking. */
    if (g_sync_good_needed > 0u) {
        if (dx < -127 || dx > 127 || raw_dy < -127 || raw_dy > 127) {
            g_resync_count++;
            note_ps2_error();
            record_raw_pkt(now, pkt_len, g_packet, 0, INPUT_PKT_ERR_SANITY, dx, dy);
            return;
        }
        g_sync_good_needed--;
        g_quarantine_drops++;
        record_raw_pkt(now, pkt_len, g_packet, 0, INPUT_PKT_ERR_QUARANTINE, dx, dy);
        return;
    }

    g_consec_errors = 0u;
    g_ps2_valid_packets++;
    record_raw_pkt(now, pkt_len, g_packet, 1, 0, dx, dy);
    push_event((int32_t)dx, (int32_t)dy, (uint8_t)(flags & 0x07u));
}

/* Inject relative motion from USB HID mouse (+Y is already down in screen coords). */
void mouse_inject_relative(int32_t dx, int32_t dy, uint8_t buttons) {
    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags) : : "memory");

    uint64_t now = pit_uptime_ms();
    uint8_t b[3] = {
        (uint8_t)(buttons & 0x07u),
        (uint8_t)(dx & 0xFF),
        (uint8_t)(dy & 0xFF)
    };
    g_usb_packets++;
    record_raw_pkt(now, 3, b, 1, INPUT_PKT_ERR_USB, (int16_t)dx, (int16_t)dy);
    push_event(dx, dy, (uint8_t)(buttons & 0x07u));

    if (rflags & (1ULL << 9)) {
        __asm__ volatile("sti" : : : "memory");
    }
}

/* Inject absolute position from USB HID tablet (0..32767 mapped to screen coords). */
void mouse_inject_absolute(uint16_t abs_x, uint16_t abs_y, uint8_t buttons) {
    if (abs_x > 32767u) abs_x = 32767u;
    if (abs_y > 32767u) abs_y = 32767u;

    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags) : : "memory");

    int32_t nx = (g_max_w > 1)
        ? (int32_t)(((uint64_t)abs_x * (uint64_t)(g_max_w - 1) + 16383ULL) / 32767ULL)
        : 0;
    int32_t ny = (g_max_h > 1)
        ? (int32_t)(((uint64_t)abs_y * (uint64_t)(g_max_h - 1) + 16383ULL) / 32767ULL)
        : 0;
    uint8_t new_btns = (uint8_t)(buttons & 0x07u);
    int32_t dx = nx - g_x;
    int32_t dy = ny - g_y;

    if (dx == 0 && dy == 0 && new_btns == g_buttons) {
        if (rflags & (1ULL << 9)) {
            __asm__ volatile("sti" : : : "memory");
        }
        return;
    }

    uint64_t now = pit_uptime_ms();
    uint8_t b[4] = {
        new_btns,
        (uint8_t)(abs_x & 0xFFu),
        (uint8_t)((abs_x >> 8) & 0xFFu),
        (uint8_t)((abs_y >> 8) & 0xFFu)
    };
    g_usb_packets++;
    record_raw_pkt(now, 4, b, 1, INPUT_PKT_ERR_USB, (int16_t)dx, (int16_t)dy);
    push_event(dx, dy, new_btns);

    if (rflags & (1ULL << 9)) {
        __asm__ volatile("sti" : : : "memory");
    }
}

bool mouse_pop_event(struct mouse_event *out) {
    if (g_tail == g_head) {
        return false;
    }
    *out = g_queue[g_tail];
    g_tail = (g_tail + 1u) & MOUSE_QUEUE_MASK;
    return true;
}

void mouse_get_diag(struct brunos_input_diag *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));

    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags) : : "memory");

    out->ps2_ctrl          = ps2_ctrl_present() ? 1u : 0u;
    out->ps2_kbd           = ps2_kbd_present() ? 1u : 0u;
    out->ps2_mouse         = ps2_mouse_present() ? 1u : 0u;
    out->pkt_size          = g_pkt_size;
    out->cycle             = g_cycle;
    out->buttons           = g_buttons;
    out->mouse_id          = g_mouse_id;
    out->touchpad_type     = g_tp_type;
    out->touchpad_info[0]  = g_tp_info[0];
    out->touchpad_info[1]  = g_tp_info[1];
    out->touchpad_info[2]  = g_tp_info[2];
    strncpy(out->touchpad_name, g_tp_name, sizeof(out->touchpad_name) - 1);
    out->touchpad_name[sizeof(out->touchpad_name) - 1] = '\0';
    out->mouse_x           = g_x;
    out->mouse_y           = g_y;
    out->total_bytes       = g_total_bytes;
    out->total_packets     = g_ps2_valid_packets;
    out->usb_packets       = g_usb_packets;
    out->quarantine_drops  = g_quarantine_drops;
    out->resync_count      = g_resync_count;
    out->overflow_count    = g_overflow_count;
    out->status_err_count  = g_status_err_count;
    out->non_aux_count     = g_non_aux_count;
    out->bat_reset_count   = g_bat_reset_count;
    out->ack_discard_count = g_ack_discard_count;
    out->queue_drop_count  = g_dropped;
    out->usb_kbd_count     = g_usb_kbd_count;
    out->usb_mouse_count   = g_usb_mouse_count;

    uint32_t cnt = g_raw_count;
    out->pkt_count = cnt;
    /* Copy oldest -> newest so UI can render newest at top or bottom easily. */
    uint32_t start = (cnt < INPUT_DIAG_MAX_PKTS) ? 0u : g_raw_head;
    for (uint32_t i = 0; i < cnt; i++) {
        out->pkts[i] = g_raw_pkts[(start + i) % INPUT_DIAG_MAX_PKTS];
    }

    if (rflags & (1ULL << 9)) {
        __asm__ volatile("sti" : : : "memory");
    }
}

int32_t mouse_x(void) { return g_x; }
int32_t mouse_y(void) { return g_y; }
uint8_t mouse_buttons(void) { return g_buttons; }
uint64_t mouse_dropped_events(void) { return g_dropped; }
