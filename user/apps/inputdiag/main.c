#include <brunos/gui.h>
#include <brunos/input_diag.h>
#include <brunos/syscall.h>
#include <brunos/theme.h>
#include <stdio.h>
#include <string.h>

#define WIN_W   680
#define WIN_H   440

static struct brunos_theme g_theme;

#define BG      (g_theme.win_bg)
#define HEADER  (g_theme.title_active)
#define ACCENT  (g_theme.accent)
#define CARD    (g_theme.panel_bg)
#define ROWALT  (theme_blend(g_theme.panel_bg, g_theme.text_primary, 8u))
#define BORDER  (g_theme.border_inactive)
#define WHITE   (g_theme.title_text)
#define FG      (g_theme.text_primary)
#define MUTED   (g_theme.text_muted)
#define OK_COL  (theme_luma(g_theme.panel_bg) >= 145u ? 0x0015803Du : 0x004ADE80u)
#define WARN_C  (theme_luma(g_theme.panel_bg) >= 145u ? 0x00B45309u : 0x00FBBF24u)
#define ERR_C   (theme_luma(g_theme.panel_bg) >= 145u ? 0x00B91C1Cu : 0x00F87171u)

static struct brunos_input_diag g_diag;

static void draw_diag(const struct win_info *win) {
    gfx_fill_rect(win, 0, 0, WIN_W, WIN_H, BG);
    gfx_fill_rect(win, 0, 0, WIN_W, 38, HEADER);
    gfx_fill_rect(win, 0, 36, WIN_W, 2, ACCENT);
    gfx_draw_text(win, 14, 11, "Input Diagnostics - Raw PS/2 Packets & Error Counters", WHITE, HEADER);

    /* Clear button in header */
    gfx_fill_rect(win, WIN_W - 86, 7, 74, 24, g_theme.btn_bg);
    gfx_draw_border(win, WIN_W - 86, 7, 74, 24, ACCENT);
    gfx_draw_text(win, WIN_W - 69, 11, "Clear", g_theme.btn_text, g_theme.btn_bg);

    char line[144];
    snprintf(line, sizeof(line),
             "PS/2: CTRL=%s KBD=%s MOUSE=%s [%s, ID 0x%02X, %uB, c%u] USB:K%u/M%u",
             g_diag.ps2_ctrl ? "OK" : "NO",
             g_diag.ps2_kbd ? "OK" : "LEG",
             g_diag.ps2_mouse ? "OK" : "NO",
             g_diag.touchpad_name[0] ? g_diag.touchpad_name : "Standard PS/2",
             g_diag.mouse_id, g_diag.pkt_size, g_diag.cycle,
             g_diag.usb_kbd_count, g_diag.usb_mouse_count);
    gfx_draw_text(win, 14, 48, line, FG, BG);

    snprintf(line, sizeof(line),
             "Cursor: (%d, %d)   Buttons: [%c %c %c]",
             g_diag.mouse_x, g_diag.mouse_y,
             (g_diag.buttons & MOUSE_BTN_LEFT) ? 'L' : '-',
             (g_diag.buttons & MOUSE_BTN_MIDDLE) ? 'M' : '-',
             (g_diag.buttons & MOUSE_BTN_RIGHT) ? 'R' : '-');
    gfx_draw_text(win, 14, 68, line, ACCENT, BG);

    /* Counter card */
    gfx_fill_rect(win, 14, 92, WIN_W - 28, 54, CARD);
    gfx_draw_border(win, 14, 92, WIN_W - 28, 54, BORDER);

    snprintf(line, sizeof(line),
             "PS/2 Bytes: %-7lu  PS/2 Valid: %-7lu  USB Pkts: %-6lu  Resyncs: %-4lu",
             g_diag.total_bytes, g_diag.total_packets,
             g_diag.usb_packets, g_diag.resync_count);
    gfx_draw_text(win, 24, 102, line,
                  (g_diag.resync_count || g_diag.overflow_count) ? WARN_C : OK_COL, CARD);

    snprintf(line, sizeof(line),
             "Ovf: %-4lu  Quar: %-4lu  StatErr: %-3lu  BATRst: %-3lu  ACK: %-3lu  Drop: %-3lu",
             g_diag.overflow_count, g_diag.quarantine_drops, g_diag.status_err_count,
             g_diag.bat_reset_count, g_diag.ack_discard_count, g_diag.queue_drop_count);
    gfx_draw_text(win, 24, 122, line,
                  (g_diag.status_err_count || g_diag.non_aux_count || g_diag.bat_reset_count) ? ERR_C : FG, CARD);

    /* Raw packet table */
    gfx_fill_rect(win, 14, 158, WIN_W - 28, 22, HEADER);
    gfx_draw_text(win, 22, 161, "TIME(ms)   RAW BYTES     FLAGS     DX     DY     STATUS", WHITE, HEADER);

    int32_t y = 180;
    if (g_diag.pkt_count == 0) {
        gfx_fill_rect(win, 14, y, WIN_W - 28, 24, CARD);
        gfx_draw_text(win, 22, y + 4, "(Move touchpad/mouse to inspect live raw packets)", MUTED, CARD);
    } else {
        int shown = 0;
        for (int i = (int)g_diag.pkt_count - 1; i >= 0 && shown < 13; i--, shown++) {
            const struct brunos_raw_pkt *p = &g_diag.pkts[i];
            uint32_t rbg = (shown & 1) ? ROWALT : CARD;
            gfx_fill_rect(win, 14, y, WIN_W - 28, 19, rbg);

            char hexbuf[18];
            if (p->len >= 4) {
                snprintf(hexbuf, sizeof(hexbuf), "%02X %02X %02X %02X",
                         p->bytes[0], p->bytes[1], p->bytes[2], p->bytes[3]);
            } else if (p->len == 3) {
                snprintf(hexbuf, sizeof(hexbuf), "%02X %02X %02X",
                         p->bytes[0], p->bytes[1], p->bytes[2]);
            } else if (p->len == 2) {
                snprintf(hexbuf, sizeof(hexbuf), "%02X %02X", p->bytes[0], p->bytes[1]);
            } else {
                snprintf(hexbuf, sizeof(hexbuf), "%02X", p->bytes[0]);
            }

            const char *st = "OK";
            uint32_t scol = OK_COL;
            if (p->err_flags & INPUT_PKT_ERR_USB)      { st = "USB";      scol = ACCENT; }
            else if (p->err_flags & INPUT_PKT_ERR_BAT) { st = "BAT_RST";  scol = ERR_C; }
            else if (p->err_flags & INPUT_PKT_ERR_STATUS)   { st = "STAT_ERR"; scol = ERR_C; }
            else if (p->err_flags & INPUT_PKT_ERR_OVERFLOW) { st = "OVERFLOW"; scol = WARN_C; }
            else if (p->err_flags & INPUT_PKT_ERR_SANITY)   { st = "SANITY";   scol = WARN_C; }
            else if (p->err_flags & INPUT_PKT_ERR_QUARANTINE) { st = "QUARANT"; scol = WARN_C; }
            else if (p->err_flags & INPUT_PKT_ERR_RESYNC)     { st = "RESYNC";  scol = WARN_C; }
            else if (p->err_flags & INPUT_PKT_ERR_ACK)      { st = "ACK_DROP"; scol = MUTED; }

            uint8_t b0 = p->bytes[0];
            char fl[9];
            fl[0] = (b0 & 0x80u) ? 'Y' : '.';
            fl[1] = (b0 & 0x40u) ? 'X' : '.';
            fl[2] = (b0 & 0x20u) ? 'y' : '.';
            fl[3] = (b0 & 0x10u) ? 'x' : '.';
            fl[4] = (b0 & 0x08u) ? '1' : '0';
            fl[5] = (b0 & 0x04u) ? 'M' : '.';
            fl[6] = (b0 & 0x02u) ? 'R' : '.';
            fl[7] = (b0 & 0x01u) ? 'L' : '.';
            fl[8] = '\0';

            snprintf(line, sizeof(line), "%8lu   %-11s   %s  %5d  %5d   %s",
                     p->ts_ms, hexbuf, fl, (int)p->dx, (int)p->dy, st);
            gfx_draw_text(win, 22, y + 2, line, p->valid ? FG : scol, rbg);
            y += 19;
        }
    }
    gfx_draw_border(win, 0, 0, WIN_W, WIN_H, BORDER);
}

int main(void) {
    (void)theme_get(&g_theme);
    struct win_info win;
    int64_t wc = win_create_flags(160, 120, WIN_W, WIN_H, WIN_FLAG_SINGLE_INSTANCE,
                                  "Input Diagnostics", &win);
    if (wc == -BRUNOS_EEXIST) {
        return 0;
    }
    if (wc < 0) {
        return 1;
    }

    (void)input_diag_get(&g_diag, 0);
    draw_diag(&win);
    (void)win_present(win.id, NULL);

    uint64_t last_bytes = g_diag.total_bytes;
    uint64_t last_pkts = g_diag.total_packets;
    uint64_t last_usb_pkts = g_diag.usb_packets;
    uint64_t last_errs = g_diag.resync_count + g_diag.overflow_count + g_diag.quarantine_drops +
                         g_diag.status_err_count + g_diag.non_aux_count +
                         g_diag.bat_reset_count + g_diag.ack_discard_count;

    for (;;) {
        struct win_event ev;
        int64_t r = win_wait_event(win.id, &ev, 80);
        if (r < 0) break;
        int need_redraw = 0;
        if (r == 1) {
            if (ev.type == WIN_EV_CLOSE) break;
            if (ev.type == WIN_EV_KEY_DOWN) {
                if (ev.keycode == KEY_ESC) break;
                if (ev.ch == 'c' || ev.ch == 'C') {
                    (void)input_diag_get(&g_diag, 1);
                    need_redraw = 1;
                }
            }
            if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
                if (ev.mouse_x >= WIN_W - 86 && ev.mouse_x < WIN_W - 12 &&
                    ev.mouse_y >= 7 && ev.mouse_y < 31) {
                    (void)input_diag_get(&g_diag, 1);
                    need_redraw = 1;
                }
            }
        }
        if (!need_redraw) {
            (void)input_diag_get(&g_diag, 0);
        }
        uint64_t errs = g_diag.resync_count + g_diag.overflow_count + g_diag.quarantine_drops +
                        g_diag.status_err_count + g_diag.non_aux_count +
                        g_diag.bat_reset_count + g_diag.ack_discard_count;
        struct brunos_theme nt;
        if (theme_get(&nt) == 0 && nt.generation != g_theme.generation) {
            g_theme = nt;
            need_redraw = 1;
        }
        if (need_redraw || g_diag.total_bytes != last_bytes ||
            g_diag.total_packets != last_pkts || g_diag.usb_packets != last_usb_pkts ||
            errs != last_errs) {
            last_bytes = g_diag.total_bytes;
            last_pkts = g_diag.total_packets;
            last_usb_pkts = g_diag.usb_packets;
            last_errs = errs;
            draw_diag(&win);
            (void)win_present(win.id, NULL);
        }
    }

    (void)win_destroy(win.id);
    return 0;
}
