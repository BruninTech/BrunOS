#include <brunos/gui.h>
#include <brunos/hwinfo.h>
#include <brunos/input.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN_W       620
#define WIN_H       460
#define PCI_ROWS    11

#define COL_BG      0x00111827u
#define COL_HEADER  0x000078D7u
#define COL_ACCENT  0x0038BDF8u
#define COL_CARD    0x001E293Bu
#define COL_ROW_ALT 0x00162032u
#define COL_BORDER  0x00334155u
#define COL_WHITE   0x00FFFFFFu
#define COL_FG      0x00E5E7EBu
#define COL_MUTED   0x0094A3B8u
#define COL_OK      0x004ADE80u
#define COL_WARN    0x00FBBF24u
#define COL_BTN     0x00263549u

static struct win_info g_win;
static struct brunos_hwinfo g_hw;
static int g_scroll = 0;

static int max_scroll(void) {
    int m = (int)g_hw.pci_count - PCI_ROWS;
    return (m > 0) ? m : 0;
}

static void render(void) {
    gfx_fill_rect(&g_win, 0, 0, WIN_W, WIN_H, COL_BG);
    gfx_fill_rect(&g_win, 0, 0, WIN_W, 48, COL_HEADER);
    gfx_fill_rect(&g_win, 0, 46, WIN_W, 2, COL_ACCENT);
    gfx_draw_text(&g_win, 16, 8,  "BrunOS 64 - Hardware Info", COL_WHITE, COL_HEADER);
    gfx_draw_text(&g_win, 16, 26,
                  g_hw.safe_mode ? "Mode: SAFE (no disk, no audio)" : "Mode: Normal",
                  g_hw.safe_mode ? COL_WARN : 0x00E1F5FEu, COL_HEADER);

    char line[96];
    /* Summary card */
    gfx_fill_rect(&g_win, 12, 58, WIN_W - 24, 134, COL_CARD);
    gfx_draw_border(&g_win, 12, 58, WIN_W - 24, 134, COL_BORDER);

    snprintf(line, sizeof(line), "CPU     : %s", g_hw.cpu_brand);
    line[72] = '\0';
    gfx_draw_text(&g_win, 22, 66, line, COL_WHITE, COL_CARD);

    snprintf(line, sizeof(line), "Vendor  : %s  Fam:%u Mod:%u Step:%u  CPUs:%u (1 active)",
             g_hw.cpu_vendor, g_hw.cpu_family, g_hw.cpu_model,
             g_hw.cpu_stepping, g_hw.logical_cpus);
    gfx_draw_text(&g_win, 22, 84, line, COL_MUTED, COL_CARD);

    uint64_t tot_mib  = (g_hw.total_pages * g_hw.page_size) / (1024ULL * 1024ULL);
    uint64_t free_mib = (g_hw.free_pages * g_hw.page_size) / (1024ULL * 1024ULL);
    uint64_t hi_mib   = (g_hw.above_4g_pages * g_hw.page_size) / (1024ULL * 1024ULL);
    snprintf(line, sizeof(line), "RAM     : %lu MiB total (%lu MiB free, %lu MiB >4G, %lu maps)",
             tot_mib, free_mib, hi_mib, g_hw.memmap_entries);
    gfx_draw_text(&g_win, 22, 102, line, COL_ACCENT, COL_CARD);

    snprintf(line, sizeof(line), "Display : %lux%lux%u  pitch=%lu B  RGB=%u:%u:%u  PAT=%s",
             g_hw.fb_width, g_hw.fb_height, g_hw.fb_bpp, g_hw.fb_pitch,
             g_hw.fb_r_size, g_hw.fb_g_size, g_hw.fb_b_size,
             g_hw.fb_pat_wc ? "WC" : "off");
    gfx_draw_text(&g_win, 22, 120, line, COL_FG, COL_CARD);

    snprintf(line, sizeof(line), "Input   : PS2=%s KBD=%s MOUSE=%s | AC97=%s (%u Hz)",
             g_hw.ps2_ctrl ? "OK" : "NO",
             g_hw.ps2_kbd ? "OK" : "LGCY",
             g_hw.ps2_mouse ? "OK" : "NO",
             g_hw.ac97_ok ? "OK" : (g_hw.noaudio ? "OFF" : "NO"),
             g_hw.ac97_ok ? g_hw.ac97_rate : 0u);
    gfx_draw_text(&g_win, 22, 138, line, COL_FG, COL_CARD);

    snprintf(line, sizeof(line), "Storage : %s", g_hw.disk_status);
    line[72] = '\0';
    gfx_draw_text(&g_win, 22, 156, line, g_hw.disk_mounted ? COL_OK : COL_WARN, COL_CARD);

    snprintf(line, sizeof(line), "ATA drv : %u detected (RW locked unless labeled BRUNOS64)", g_hw.ata_count);
    gfx_draw_text(&g_win, 22, 174, line, COL_MUTED, COL_CARD);

    /* PCI Table */
    snprintf(line, sizeof(line), "PCI Devices (%u found, Up/Down to scroll):", g_hw.pci_count);
    gfx_draw_text(&g_win, 14, 200, line, COL_ACCENT, COL_BG);

    int32_t ty = 220;
    gfx_fill_rect(&g_win, 12, ty, WIN_W - 24, 20, COL_HEADER);
    gfx_draw_text(&g_win, 20, ty + 2, "BUS:DV.F  VID :DID   CLS:SB  IRQ  TYPE", COL_WHITE, COL_HEADER);
    ty += 20;

    for (int r = 0; r < PCI_ROWS; r++) {
        int idx = g_scroll + r;
        uint32_t rbg = (r & 1) ? COL_ROW_ALT : COL_CARD;
        gfx_fill_rect(&g_win, 12, ty, WIN_W - 24, 18, rbg);
        if (idx < (int)g_hw.pci_count) {
            const struct brunos_pci_entry *p = &g_hw.pci[idx];
            snprintf(line, sizeof(line), "%02X:%02X.%u   %04X:%04X  %02X :%02X  %3u  %s",
                     p->bus, p->slot, p->func,
                     p->vendor_id, p->device_id,
                     p->class_code, p->subclass,
                     p->irq_line,
                     hwinfo_pci_class_name(p->class_code, p->subclass));
            gfx_draw_text(&g_win, 20, ty + 1, line, COL_FG, rbg);
        }
        ty += 18;
    }
    gfx_draw_border(&g_win, 12, 220, WIN_W - 24, 20 + PCI_ROWS * 18, COL_BORDER);

    /* Buttons */
    gfx_fill_rect(&g_win, 12, 424, 90, 26, COL_BTN);
    gfx_draw_border(&g_win, 12, 424, 90, 26, COL_BORDER);
    gfx_draw_text(&g_win, 40, 429, "Up", COL_WHITE, COL_BTN);

    gfx_fill_rect(&g_win, 110, 424, 90, 26, COL_BTN);
    gfx_draw_border(&g_win, 110, 424, 90, 26, COL_BORDER);
    gfx_draw_text(&g_win, 138, 429, "Down", COL_WHITE, COL_BTN);

    gfx_fill_rect(&g_win, 518, 424, 90, 26, COL_HEADER);
    gfx_draw_text(&g_win, 545, 429, "Close", COL_WHITE, COL_HEADER);

    gfx_draw_border(&g_win, 0, 0, WIN_W, WIN_H, COL_BORDER);
}

int main(void) {
    (void)hwinfo_get(&g_hw);
    if (win_create(200, 120, WIN_W, WIN_H, "Hardware Info", &g_win) < 0) {
        return 1;
    }
    render();
    (void)win_present(g_win.id, NULL);

    for (;;) {
        struct win_event ev;
        int64_t r = win_wait_event(g_win.id, &ev, 250);
        if (r < 0) break;
        if (r == 1) {
            if (ev.type == WIN_EV_CLOSE) break;
            if (ev.type == WIN_EV_KEY_DOWN) {
                if (ev.keycode == KEY_ESC || ev.keycode == KEY_ENTER) break;
                if (ev.keycode == KEY_UP && g_scroll > 0) {
                    g_scroll--;
                    render();
                    (void)win_present(g_win.id, NULL);
                } else if (ev.keycode == KEY_DOWN && g_scroll < max_scroll()) {
                    g_scroll++;
                    render();
                    (void)win_present(g_win.id, NULL);
                } else if (ev.keycode == KEY_PGUP) {
                    g_scroll -= PCI_ROWS;
                    if (g_scroll < 0) g_scroll = 0;
                    render();
                    (void)win_present(g_win.id, NULL);
                } else if (ev.keycode == KEY_PGDN) {
                    g_scroll += PCI_ROWS;
                    if (g_scroll > max_scroll()) g_scroll = max_scroll();
                    render();
                    (void)win_present(g_win.id, NULL);
                }
            } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
                if (ev.mouse_y >= 424 && ev.mouse_y < 450) {
                    if (ev.mouse_x >= 12 && ev.mouse_x < 102 && g_scroll > 0) {
                        g_scroll -= 3;
                        if (g_scroll < 0) g_scroll = 0;
                        render();
                        (void)win_present(g_win.id, NULL);
                    } else if (ev.mouse_x >= 110 && ev.mouse_x < 200 && g_scroll < max_scroll()) {
                        g_scroll += 3;
                        if (g_scroll > max_scroll()) g_scroll = max_scroll();
                        render();
                        (void)win_present(g_win.id, NULL);
                    } else if (ev.mouse_x >= 518 && ev.mouse_x < 608) {
                        break;
                    }
                }
            }
        }
    }

    (void)win_destroy(g_win.id);
    return 0;
}
