#include <brunos/audio.h>
#include <brunos/fs.h>
#include <brunos/gui.h>
#include <brunos/input.h>
#include <brunos/syscall.h>
#include <brunos/sysinfo.h>
#include <brunos/theme.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "minimp3.h"

#define WIN_W       540
#define WIN_H       440
#define TASKBAR_H   38

static struct brunos_theme g_theme;

#define COL_BG      (g_theme.win_bg)
#define COL_PANEL   (g_theme.panel_bg)
#define COL_CARD    (theme_blend(g_theme.win_bg, g_theme.panel_bg, 50u))
#define COL_BORDER  (g_theme.border_inactive)
#define COL_TEAL    0x000D9488u
#define COL_TEAL_HI 0x0014B8A6u
#define COL_BTN     (g_theme.btn_bg)
#define COL_SEL     (g_theme.accent)
#define COL_TEXT    (g_theme.text_primary)
#define COL_MUTED   (g_theme.text_muted)
#define COL_DIR     (theme_luma(g_theme.panel_bg) >= 145u ? 0x00B45309u : 0x00FBBF24u)
#define COL_OK      (theme_luma(g_theme.panel_bg) >= 145u ? 0x0015803Du : 0x004ADE80u)
#define COL_ERR     (theme_luma(g_theme.panel_bg) >= 145u ? 0x00B91C1Cu : 0x00F87171u)

#define MAX_ENTRIES 128
#define LIST_X      16
#define LIST_Y      246
#define LIST_W      508
#define LIST_H      156
#define LIST_ROWS   7
#define ROW_H       22

#define SEEK_X      16
#define SEEK_Y      134
#define SEEK_W      508
#define SEEK_H      14

#define BTN_Y       172
#define BTN_H       32

#define MP3_IN_BUF  16384
#define MP3_MAX_IDX 32768u

#define TARGET_QUEUE_FRAMES 12288u /* keep ~278 ms queued with 4096-frame headroom in 16384-frame ring */

enum track_fmt { FMT_NONE = 0, FMT_WAV = 1, FMT_MP3 = 2 };
enum play_state { ST_STOPPED = 0, ST_PLAYING = 1, ST_PAUSED = 2 };

struct file_entry {
    char     name[VFS_NAME_MAX];
    uint32_t type;
    uint64_t size;
};

static struct win_info g_win;
static int g_disk_ok = 0;
static int g_audio_ok = 0;
static char g_dir[VFS_PATH_MAX];
static struct file_entry g_entries[MAX_ENTRIES];
static int g_entry_count = 0;
static int g_sel_entry = -1;
static int g_scroll = 0;
static int g_last_click_idx = -1;
static uint64_t g_last_click_ms = 0;

/* Active track state */
static enum track_fmt g_fmt = FMT_NONE;
static enum play_state g_state = ST_STOPPED;
static int g_fd = -1;
static int g_audio = -1;
static int g_volume = 80;
static char g_track_name[VFS_NAME_MAX];
static char g_track_path[VFS_PATH_MAX];
static uint32_t g_rate = 0;
static uint8_t  g_channels = 0;
static uint16_t g_bits = 16;
static uint32_t g_total_ms = 0;
static uint32_t g_pos_ms = 0;
static uint32_t g_last_ui_sec = UINT32_MAX;
static char g_status[80] = "Ready";
static uint32_t g_status_col = 0x0094A3B8u;

/* WAV state */
static uint64_t g_wav_data_off = 0;
static uint64_t g_wav_data_size = 0;
static uint64_t g_wav_pos = 0;

/* MP3 state */
static mp3dec_t g_mp3d;
static uint8_t g_mp3_buf[MP3_IN_BUF];
static int g_mp3_buf_pos = 0;
static int g_mp3_buf_len = 0;
static uint64_t g_mp3_file_off = 0;
static uint32_t *g_mp3_frame_offs = NULL;
static uint32_t g_mp3_frame_count = 0;
static uint32_t g_mp3_samples_per_frame = 1152;
static uint64_t g_mp3_total_samples = 0;
static uint64_t g_mp3_played_samples = 0;

/* Decode scratch */
static uint8_t g_wav_raw[8192];
static int16_t g_pcm_buf[8192]; /* big enough for WAV conversion and MP3 frames */
static size_t  g_mp3_pcm_off = 0;
static size_t  g_mp3_pcm_bytes = 0;

static int pt_in(int32_t px, int32_t py, int32_t x, int32_t y, int32_t w, int32_t h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

static void set_status(const char *msg, uint32_t col) {
    strncpy(g_status, msg, sizeof(g_status) - 1);
    g_status[sizeof(g_status) - 1] = '\0';
    g_status_col = col;
}

static int ends_with_ci(const char *s, const char *suf) {
    size_t sl = strlen(s), xl = strlen(suf);
    if (sl < xl) return 0;
    return strcasecmp(s + sl - xl, suf) == 0;
}

static int is_audio_file(const char *name) {
    return ends_with_ci(name, ".wav") || ends_with_ci(name, ".mp3");
}

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void draw_btn(int32_t x, int32_t y, int32_t w, int32_t h,
                     const char *lbl, uint32_t bg, uint32_t bdr) {
    gfx_fill_rect(&g_win, x, y, w, h, bg);
    gfx_draw_border(&g_win, x, y, w, h, bdr);
    int32_t tx = x + (w - (int32_t)strlen(lbl) * FONT_WIDTH) / 2;
    int32_t ty = y + (h - FONT_HEIGHT) / 2;
    if (tx < x + 2) tx = x + 2;
    gfx_draw_text(&g_win, tx, ty, lbl, COL_TEXT, bg);
}

static void draw_clipped(int32_t x, int32_t y, const char *s, int max_ch,
                         uint32_t fg, uint32_t bg) {
    char buf[96];
    if (max_ch >= (int)sizeof(buf)) max_ch = (int)sizeof(buf) - 1;
    int len = (int)strlen(s);
    if (len > max_ch) {
        if (max_ch > 3) {
            memcpy(buf, s, (size_t)(max_ch - 3));
            buf[max_ch - 3] = '.';
            buf[max_ch - 2] = '.';
            buf[max_ch - 1] = '.';
            buf[max_ch] = '\0';
        } else {
            memcpy(buf, s, (size_t)max_ch);
            buf[max_ch] = '\0';
        }
    } else {
        memcpy(buf, s, (size_t)len + 1);
    }
    gfx_draw_text(&g_win, x, y, buf, fg, bg);
}

static void format_time(char buf[16], uint32_t ms) {
    uint32_t s = ms / 1000u;
    snprintf(buf, 16, "%02u:%02u", s / 60u, s % 60u);
}

static void close_track(void) {
    if (g_audio >= 0) {
        (void)audio_close(g_audio);
        g_audio = -1;
    }
    if (g_fd >= 0) {
        (void)close(g_fd);
        g_fd = -1;
    }
    if (g_mp3_frame_offs != NULL) {
        free(g_mp3_frame_offs);
        g_mp3_frame_offs = NULL;
    }
    g_fmt = FMT_NONE;
    g_state = ST_STOPPED;
    g_mp3_frame_count = 0;
    g_mp3_buf_pos = 0;
    g_mp3_buf_len = 0;
    g_mp3_pcm_off = 0;
    g_mp3_pcm_bytes = 0;
    g_mp3_total_samples = 0;
    g_mp3_played_samples = 0;
    g_wav_pos = 0;
    g_wav_data_size = 0;
    g_pos_ms = 0;
    g_total_ms = 0;
    g_rate = 0;
    g_channels = 0;
}

static uint32_t skip_id3v2(int fd, uint64_t fsize) {
    uint8_t hdr[10];
    if (fsize < 10) return 0;
    (void)sys_seek(fd, 0, VFS_SEEK_SET);
    if (read(fd, hdr, 10) != 10) return 0;
    if (hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') {
        uint32_t sz = ((uint32_t)(hdr[6] & 0x7Fu) << 21) |
                      ((uint32_t)(hdr[7] & 0x7Fu) << 14) |
                      ((uint32_t)(hdr[8] & 0x7Fu) << 7) |
                      ((uint32_t)(hdr[9] & 0x7Fu));
        uint32_t total = 10u + sz;
        return (total < fsize) ? total : 0u;
    }
    return 0;
}

static int mp3_refill(void) {
    if (g_mp3_buf_pos > 0) {
        int rem = g_mp3_buf_len - g_mp3_buf_pos;
        if (rem > 0) {
            memmove(g_mp3_buf, g_mp3_buf + g_mp3_buf_pos, (size_t)rem);
        }
        g_mp3_buf_len = rem;
        g_mp3_buf_pos = 0;
    }
    int space = MP3_IN_BUF - g_mp3_buf_len;
    if (space <= 0) return g_mp3_buf_len;
    int64_t n = read(g_fd, g_mp3_buf + g_mp3_buf_len, (size_t)space);
    if (n > 0) {
        g_mp3_buf_len += (int)n;
        g_mp3_file_off += (uint64_t)n;
    }
    return g_mp3_buf_len;
}

static int open_wav(const char *path, uint64_t fsize) {
    int fd = (int)open(path, O_RDONLY);
    if (fd < 0) return -1;

    uint8_t hdr[12];
    if (read(fd, hdr, 12) != 12 ||
        memcmp(hdr, "RIFF", 4) != 0 ||
        memcmp(hdr + 8, "WAVE", 4) != 0) {
        close(fd);
        return -1;
    }

    int got_fmt = 0, got_data = 0;
    uint16_t audio_fmt = 0, ch = 0, bits = 0;
    uint32_t rate = 0;
    uint64_t data_off = 0, data_sz = 0;
    uint64_t pos = 12;

    while (pos + 8 <= fsize && !(got_fmt && got_data)) {
        uint8_t chdr[8];
        if (sys_seek(fd, (int64_t)pos, VFS_SEEK_SET) < 0) break;
        if (read(fd, chdr, 8) != 8) break;
        uint32_t csz = rd_le32(chdr + 4);
        if (memcmp(chdr, "fmt ", 4) == 0 && csz >= 16) {
            uint8_t fb[16];
            if (read(fd, fb, 16) != 16) break;
            audio_fmt = rd_le16(fb + 0);
            ch        = rd_le16(fb + 2);
            rate      = rd_le32(fb + 4);
            bits      = rd_le16(fb + 14);
            got_fmt = 1;
        } else if (memcmp(chdr, "data", 4) == 0) {
            data_off = pos + 8;
            data_sz = csz;
            if (data_off + data_sz > fsize) {
                data_sz = fsize - data_off;
            }
            got_data = 1;
        }
        pos += 8ULL + (uint64_t)csz + (csz & 1u);
    }

    if (!got_fmt || !got_data || audio_fmt != 1u ||
        (ch != 1u && ch != 2u) || (bits != 8u && bits != 16u) ||
        rate < 8000u || rate > 96000u || data_sz == 0) {
        close(fd);
        return -1;
    }

    g_audio = audio_open(rate, (uint8_t)ch, 16);
    if (g_audio < 0) {
        close(fd);
        return -2;
    }
    (void)audio_set_volume(g_audio, g_volume);
    (void)sys_seek(fd, (int64_t)data_off, VFS_SEEK_SET);

    g_fd = fd;
    g_fmt = FMT_WAV;
    g_rate = rate;
    g_channels = (uint8_t)ch;
    g_bits = bits;
    g_wav_data_off = data_off;
    g_wav_data_size = data_sz;
    g_wav_pos = 0;

    uint64_t bytes_per_sec = (uint64_t)rate * (uint64_t)ch * ((uint64_t)bits / 8u);
    g_total_ms = (bytes_per_sec > 0) ? (uint32_t)((data_sz * 1000ULL) / bytes_per_sec) : 0;
    g_pos_ms = 0;
    return 0;
}

static bool mp3_parse_hdr(const uint8_t *h, uint32_t *out_rate, uint8_t *out_ch,
                          uint32_t *out_spf, uint32_t *out_frame_bytes) {
    if (h[0] != 0xFFu || (h[1] & 0xE0u) != 0xE0u) return false;
    uint8_t ver_id = (uint8_t)((h[1] >> 3) & 3u);
    uint8_t layer  = (uint8_t)((h[1] >> 1) & 3u);
    uint8_t br_idx = (uint8_t)((h[2] >> 4) & 0xFu);
    uint8_t sr_idx = (uint8_t)((h[2] >> 2) & 3u);
    uint8_t pad    = (uint8_t)((h[2] >> 1) & 1u);
    uint8_t mode   = (uint8_t)((h[3] >> 6) & 3u);

    if (ver_id == 1u || layer != 1u || br_idx == 0u || br_idx == 15u || sr_idx == 3u) {
        return false; /* Layer III only */
    }
    static const uint16_t br_v1_l3[16] = {
        0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
    };
    static const uint16_t br_v2_l3[16] = {
        0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0
    };
    static const uint32_t sr_v1[3]   = { 44100, 48000, 32000 };
    static const uint32_t sr_v2[3]   = { 22050, 24000, 16000 };
    static const uint32_t sr_v25[3]  = { 11025, 12000, 8000 };

    uint32_t rate = (ver_id == 3u) ? sr_v1[sr_idx] :
                    ((ver_id == 2u) ? sr_v2[sr_idx] : sr_v25[sr_idx]);
    uint32_t br_kbps = (ver_id == 3u) ? br_v1_l3[br_idx] : br_v2_l3[br_idx];
    uint32_t spf = (ver_id == 3u) ? 1152u : 576u;
    uint32_t fbytes = ((ver_id == 3u) ? 144u : 72u) * br_kbps * 1000u / rate + pad;
    if (fbytes < 16u || fbytes > 4096u) return false;

    *out_rate = rate;
    *out_ch = (mode == 3u) ? 1u : 2u;
    *out_spf = spf;
    *out_frame_bytes = fbytes;
    return true;
}

static int open_mp3(const char *path, uint64_t fsize) {
    int fd = (int)open(path, O_RDONLY);
    if (fd < 0) return -1;

    uint32_t start = skip_id3v2(fd, fsize);
    uint32_t *offs = (uint32_t *)malloc(MP3_MAX_IDX * sizeof(uint32_t));
    if (offs == NULL) {
        close(fd);
        return -1;
    }

    /* Fast single-pass header scan for accurate duration & seeking. */
    uint32_t first_rate = 0, first_spf = 1152u;
    uint8_t first_ch = 2u;
    uint32_t fcount = 0;
    uint64_t pos = start;
    uint8_t scan[8192];
    uint64_t scan_base = 0;
    int scan_len = 0;

    while (pos + 4 <= fsize && fcount < MP3_MAX_IDX) {
        if (pos < scan_base || pos + 4 > scan_base + (uint64_t)scan_len) {
            if (sys_seek(fd, (int64_t)pos, VFS_SEEK_SET) < 0) break;
            int64_t n = read(fd, scan, sizeof(scan));
            if (n < 4) break;
            scan_base = pos;
            scan_len = (int)n;
        }
        const uint8_t *h = scan + (pos - scan_base);
        uint32_t rate = 0, spf = 0, fbytes = 0;
        uint8_t ch = 0;
        if (mp3_parse_hdr(h, &rate, &ch, &spf, &fbytes) && pos + fbytes <= fsize) {
            if (fcount == 0) {
                first_rate = rate;
                first_ch = ch;
                first_spf = spf;
            }
            offs[fcount++] = (uint32_t)pos;
            pos += fbytes;
        } else {
            pos++;
        }
    }

    if (fcount == 0 || first_rate < 8000u || first_rate > 96000u) {
        free(offs);
        close(fd);
        return -1;
    }

    g_audio = audio_open(first_rate, first_ch, 16);
    if (g_audio < 0) {
        free(offs);
        close(fd);
        return -2;
    }
    (void)audio_set_volume(g_audio, g_volume);

    mp3dec_init(&g_mp3d);
    (void)sys_seek(fd, (int64_t)offs[0], VFS_SEEK_SET);

    g_fd = fd;
    g_fmt = FMT_MP3;
    g_rate = first_rate;
    g_channels = first_ch;
    g_bits = 16;
    g_mp3_file_off = offs[0];
    g_mp3_frame_offs = offs;
    g_mp3_frame_count = fcount;
    g_mp3_samples_per_frame = first_spf;
    g_mp3_total_samples = (uint64_t)fcount * (uint64_t)first_spf;
    g_mp3_played_samples = 0;
    g_mp3_buf_pos = 0;
    g_mp3_buf_len = 0;
    g_mp3_pcm_off = 0;
    g_mp3_pcm_bytes = 0;
    g_total_ms = (uint32_t)((g_mp3_total_samples * 1000ULL) / (uint64_t)first_rate);
    g_pos_ms = 0;
    return 0;
}

static void start_track_entry(int idx) {
    if (idx < 0 || idx >= g_entry_count) return;
    const struct file_entry *fe = &g_entries[idx];
    if (fe->type != VFS_TYPE_FILE || !is_audio_file(fe->name)) return;

    char full[VFS_PATH_MAX];
    size_t dlen = strlen(g_dir);
    if (dlen > 0 && g_dir[dlen - 1] == '/') {
        snprintf(full, sizeof(full), "%s%s", g_dir, fe->name);
    } else {
        snprintf(full, sizeof(full), "%s/%s", g_dir, fe->name);
    }

    close_track();

    int rc = -1;
    if (ends_with_ci(fe->name, ".wav")) {
        rc = open_wav(full, fe->size);
    } else {
        rc = open_mp3(full, fe->size);
    }
    if (rc == -2) {
        set_status("No audio device available", COL_ERR);
        return;
    }
    if (rc != 0) {
        set_status("Unsupported or corrupt audio file", COL_ERR);
        return;
    }

    strncpy(g_track_name, fe->name, sizeof(g_track_name) - 1);
    g_track_name[sizeof(g_track_name) - 1] = '\0';
    strncpy(g_track_path, full, sizeof(g_track_path) - 1);
    g_track_path[sizeof(g_track_path) - 1] = '\0';
    g_sel_entry = idx;
    g_state = ST_PLAYING;
    g_last_ui_sec = UINT32_MAX;
    set_status("Playing", COL_OK);
}

static int find_next_track(int dir) {
    if (g_entry_count == 0) return -1;
    int start = (g_sel_entry >= 0) ? g_sel_entry : 0;
    for (int step = 1; step <= g_entry_count; step++) {
        int i = (start + dir * step) % g_entry_count;
        if (i < 0) i += g_entry_count;
        if (g_entries[i].type == VFS_TYPE_FILE && is_audio_file(g_entries[i].name)) {
            return i;
        }
    }
    return -1;
}

static void seek_to_ratio(int num, int den) {
    if (g_fmt == FMT_NONE || den <= 0) return;
    if (num < 0) num = 0;
    if (num > den) num = den;

    if (g_audio >= 0) {
        (void)audio_flush(g_audio);
    }

    if (g_fmt == FMT_WAV) {
        uint64_t frame_bytes = (uint64_t)g_channels * ((uint64_t)g_bits / 8u);
        uint64_t target = (g_wav_data_size * (uint64_t)num) / (uint64_t)den;
        target = (target / frame_bytes) * frame_bytes;
        if (target > g_wav_data_size) target = g_wav_data_size;
        (void)sys_seek(g_fd, (int64_t)(g_wav_data_off + target), VFS_SEEK_SET);
        g_wav_pos = target;
        uint64_t bps = (uint64_t)g_rate * frame_bytes;
        g_pos_ms = (bps > 0) ? (uint32_t)((target * 1000ULL) / bps) : 0;
    } else if (g_fmt == FMT_MP3 && g_mp3_frame_offs != NULL && g_mp3_frame_count > 0) {
        uint32_t fi = (uint32_t)(((uint64_t)(g_mp3_frame_count - 1u) * (uint64_t)num) / (uint64_t)den);
        g_mp3_played_samples = (uint64_t)fi * (uint64_t)g_mp3_samples_per_frame;
        g_mp3_file_off = g_mp3_frame_offs[fi];
        g_mp3_buf_pos = 0;
        g_mp3_buf_len = 0;
        g_mp3_pcm_off = 0;
        g_mp3_pcm_bytes = 0;
        mp3dec_init(&g_mp3d);
        (void)sys_seek(g_fd, (int64_t)g_mp3_file_off, VFS_SEEK_SET);
        g_pos_ms = (uint32_t)((g_mp3_played_samples * 1000ULL) / (uint64_t)g_rate);
    }
    g_last_ui_sec = UINT32_MAX;
}

static void seek_by_ms(int32_t delta_ms) {
    if (g_fmt == FMT_NONE || g_total_ms == 0) return;
    int64_t next = (int64_t)g_pos_ms + (int64_t)delta_ms;
    if (next < 0) next = 0;
    if (next > (int64_t)g_total_ms) next = (int64_t)g_total_ms;
    seek_to_ratio((int)next, (int)g_total_ms);
}

static void pump_audio(void) {
    if (g_state != ST_PLAYING || g_audio < 0 || g_fd < 0) return;

    int64_t queued_bytes = audio_get_queued(g_audio);
    if (queued_bytes < 0) return;
    int64_t target_bytes = (int64_t)TARGET_QUEUE_FRAMES * (int64_t)g_channels * 2;

    while (queued_bytes < target_bytes) {
        if (g_fmt == FMT_WAV) {
            if (g_wav_pos >= g_wav_data_size) {
                if (queued_bytes <= 0) {
                    int nxt = find_next_track(1);
                    if (nxt >= 0 && nxt != g_sel_entry) {
                        start_track_entry(nxt);
                    } else {
                        close_track();
                        set_status("Finished", COL_MUTED);
                    }
                }
                break;
            }
            uint64_t rem = g_wav_data_size - g_wav_pos;
            size_t want = (g_bits == 8u) ? 2048u : 4096u;
            if ((uint64_t)want > rem) want = (size_t)rem;
            int64_t n = read(g_fd, g_wav_raw, want);
            if (n <= 0) {
                g_wav_pos = g_wav_data_size;
                break;
            }
            const void *pcm_ptr = g_wav_raw;
            size_t pcm_bytes = (size_t)n;
            if (g_bits == 8u) {
                for (int64_t i = 0; i < n; i++) {
                    g_pcm_buf[i] = (int16_t)(((int32_t)g_wav_raw[i] - 128) * 256);
                }
                pcm_ptr = g_pcm_buf;
                pcm_bytes = (size_t)n * 2u;
            }
            int64_t w = audio_write(g_audio, pcm_ptr, pcm_bytes);
            if (w <= 0) break;
            if (g_bits == 8u) {
                uint64_t consumed = (uint64_t)w / 2u;
                g_wav_pos += consumed;
                if (consumed < (uint64_t)n) {
                    (void)sys_seek(g_fd, (int64_t)(g_wav_data_off + g_wav_pos), VFS_SEEK_SET);
                }
            } else {
                g_wav_pos += (uint64_t)w;
                if ((uint64_t)w < (uint64_t)n) {
                    (void)sys_seek(g_fd, (int64_t)(g_wav_data_off + g_wav_pos), VFS_SEEK_SET);
                }
            }
            queued_bytes += w;
            uint64_t bps = (uint64_t)g_rate * (uint64_t)g_channels * ((uint64_t)g_bits / 8u);
            g_pos_ms = (bps > 0) ? (uint32_t)((g_wav_pos * 1000ULL) / bps) : 0;
        } else if (g_fmt == FMT_MP3) {
            /* Drain any pending decoded PCM from a previous partial audio_write() first. */
            if (g_mp3_pcm_off < g_mp3_pcm_bytes) {
                const uint8_t *bp = (const uint8_t *)g_pcm_buf;
                int64_t w = audio_write(g_audio, bp + g_mp3_pcm_off,
                                        g_mp3_pcm_bytes - g_mp3_pcm_off);
                if (w <= 0) break;
                g_mp3_pcm_off += (size_t)w;
                queued_bytes += w;
                if (g_mp3_pcm_off >= g_mp3_pcm_bytes) {
                    g_mp3_pcm_off = 0;
                    g_mp3_pcm_bytes = 0;
                }
                continue;
            }
            int avail = g_mp3_buf_len - g_mp3_buf_pos;
            if (avail < 2048) {
                avail = mp3_refill();
            }
            if (avail <= 0) {
                if (queued_bytes <= 0) {
                    int nxt = find_next_track(1);
                    if (nxt >= 0 && nxt != g_sel_entry) {
                        start_track_entry(nxt);
                    } else {
                        close_track();
                        set_status("Finished", COL_MUTED);
                    }
                }
                break;
            }
            mp3dec_frame_info_t info;
            int samples = mp3dec_decode_frame(&g_mp3d,
                                              g_mp3_buf + g_mp3_buf_pos,
                                              avail,
                                              g_pcm_buf,
                                              &info);
            if (info.frame_bytes <= 0) {
                g_mp3_buf_pos = g_mp3_buf_len;
                continue;
            }
            g_mp3_buf_pos += info.frame_bytes;
            if (samples > 0) {
                g_mp3_pcm_bytes = (size_t)samples * (size_t)info.channels * 2u;
                g_mp3_pcm_off = 0;
                g_mp3_played_samples += (uint64_t)samples;
                g_pos_ms = (uint32_t)((g_mp3_played_samples * 1000ULL) / (uint64_t)g_rate);
                int64_t w = audio_write(g_audio, g_pcm_buf, g_mp3_pcm_bytes);
                if (w > 0) {
                    g_mp3_pcm_off += (size_t)w;
                    queued_bytes += w;
                    if (g_mp3_pcm_off >= g_mp3_pcm_bytes) {
                        g_mp3_pcm_off = 0;
                        g_mp3_pcm_bytes = 0;
                    }
                } else {
                    break;
                }
            }
        } else {
            break;
        }
    }
}

static int cmp_entry(const void *a, const void *b) {
    const struct file_entry *ea = (const struct file_entry *)a;
    const struct file_entry *eb = (const struct file_entry *)b;
    int da = (ea->type == VFS_TYPE_DIR) ? 0 : 1;
    int db = (eb->type == VFS_TYPE_DIR) ? 0 : 1;
    if (da != db) return da - db;
    return strcasecmp(ea->name, eb->name);
}

static void load_dir(const char *path) {
    strncpy(g_dir, path, sizeof(g_dir) - 1);
    g_dir[sizeof(g_dir) - 1] = '\0';
    g_entry_count = 0;
    g_sel_entry = -1;
    g_scroll = 0;

    int fd = (int)open(path, O_RDONLY);
    if (fd < 0) return;

    struct vfs_dirent ent;
    while (g_entry_count < MAX_ENTRIES && readdir(fd, &ent) == 1) {
        if (strcmp(ent.name, ".") == 0 || strcmp(ent.name, "..") == 0) continue;
        if (ent.type == VFS_TYPE_FILE && !is_audio_file(ent.name)) continue;
        struct file_entry *fe = &g_entries[g_entry_count++];
        strncpy(fe->name, ent.name, sizeof(fe->name) - 1);
        fe->name[sizeof(fe->name) - 1] = '\0';
        fe->type = ent.type;
        fe->size = ent.size;
    }
    close(fd);

    if (g_entry_count > 1) {
        qsort(g_entries, (size_t)g_entry_count, sizeof(g_entries[0]), cmp_entry);
    }
    for (int i = 0; i < g_entry_count; i++) {
        if (g_entries[i].type == VFS_TYPE_FILE) {
            g_sel_entry = i;
            break;
        }
    }
}

static void render(void) {
    gfx_fill_rect(&g_win, 0, 0, WIN_W, WIN_H, COL_BG);

    /* Header */
    gfx_fill_rect(&g_win, 0, 0, WIN_W, 42, COL_PANEL);
    gfx_fill_rect(&g_win, 0, 42, WIN_W, 1, COL_BORDER);
    gfx_fill_rect(&g_win, 16, 10, 22, 22, COL_TEAL);
    gfx_draw_text(&g_win, 23, 13, "*", COL_TEXT, COL_TEAL);
    gfx_draw_text(&g_win, 48, 13, "Music Player", COL_TEXT, COL_PANEL);
    gfx_draw_text(&g_win, 412, 13, g_audio_ok ? "AC97 48kHz" : "No Audio",
                  g_audio_ok ? COL_TEAL_HI : COL_ERR, COL_PANEL);

    /* Now playing card */
    gfx_fill_rect(&g_win, 16, 54, 508, 70, COL_CARD);
    gfx_draw_border(&g_win, 16, 54, 508, 70, COL_BORDER);
    if (g_fmt == FMT_NONE) {
        gfx_draw_text(&g_win, 28, 66, "No track loaded", COL_TEXT, COL_CARD);
        gfx_draw_text(&g_win, 28, 92, "Browse /disk/Music for WAV or MP3 files", COL_MUTED, COL_CARD);
    } else {
        draw_clipped(28, 66, g_track_name, 52, COL_TEXT, COL_CARD);
        char meta[64];
        snprintf(meta, sizeof(meta), "%s  |  %u Hz  |  %s  |  %s",
                 (g_fmt == FMT_WAV) ? "WAV" : "MP3",
                 g_rate,
                 (g_channels == 1) ? "Mono" : "Stereo",
                 (g_state == ST_PLAYING) ? "Playing" :
                 ((g_state == ST_PAUSED) ? "Paused" : "Stopped"));
        gfx_draw_text(&g_win, 28, 92, meta,
                      (g_state == ST_PLAYING) ? COL_TEAL_HI : COL_MUTED, COL_CARD);
    }

    /* Seek bar */
    gfx_fill_rect(&g_win, SEEK_X, SEEK_Y, SEEK_W, SEEK_H, COL_PANEL);
    gfx_draw_border(&g_win, SEEK_X, SEEK_Y, SEEK_W, SEEK_H, COL_BORDER);
    if (g_total_ms > 0) {
        uint32_t fw = (uint32_t)(((uint64_t)(SEEK_W - 4) * g_pos_ms) / g_total_ms);
        if (fw > (uint32_t)(SEEK_W - 4)) fw = (uint32_t)(SEEK_W - 4);
        if (fw > 0) {
            gfx_fill_rect(&g_win, SEEK_X + 2, SEEK_Y + 2, (int32_t)fw, SEEK_H - 4, COL_TEAL_HI);
        }
    }
    char t0[16], t1[16];
    format_time(t0, g_pos_ms);
    format_time(t1, g_total_ms);
    gfx_draw_text(&g_win, SEEK_X, 152, t0, COL_MUTED, COL_BG);
    gfx_draw_text(&g_win, SEEK_X + SEEK_W - 40, 152, t1, COL_MUTED, COL_BG);

    /* Transport controls */
    draw_btn(16,  BTN_Y, 76, BTN_H, "Prev", COL_BTN, COL_BORDER);
    draw_btn(100, BTN_Y, 96, BTN_H, (g_state == ST_PLAYING) ? "Pause" : "Play",
             COL_TEAL, COL_TEAL_HI);
    draw_btn(204, BTN_Y, 76, BTN_H, "Next", COL_BTN, COL_BORDER);
    draw_btn(288, BTN_Y, 70, BTN_H, "Stop", COL_BTN, COL_BORDER);

    /* Volume controls */
    draw_btn(370, BTN_Y + 3, 26, 26, "-", COL_BTN, COL_BORDER);
    gfx_fill_rect(&g_win, 400, BTN_Y + 3, 90, 26, COL_PANEL);
    gfx_draw_border(&g_win, 400, BTN_Y + 3, 90, 26, COL_BORDER);
    int32_t vw = (86 * g_volume) / 100;
    if (vw > 0) {
        gfx_fill_rect(&g_win, 402, BTN_Y + 5, vw, 22, COL_TEAL);
    }
    char vbuf[16];
    snprintf(vbuf, sizeof(vbuf), "%d%%", g_volume);
    gfx_draw_text(&g_win, 430, BTN_Y + 8, vbuf, COL_TEXT, (g_volume >= 50) ? COL_TEAL : COL_PANEL);
    draw_btn(494, BTN_Y + 3, 26, 26, "+", COL_BTN, COL_BORDER);

    /* File browser */
    gfx_fill_rect(&g_win, 16, 214, 446, 26, COL_PANEL);
    gfx_draw_border(&g_win, 16, 214, 446, 26, COL_BORDER);
    draw_clipped(24, 219, g_disk_ok ? g_dir : "(no /disk mounted)", 52, COL_TEXT, COL_PANEL);
    draw_btn(470, 214, 54, 26, "Up", COL_BTN, COL_BORDER);

    gfx_fill_rect(&g_win, LIST_X, LIST_Y, LIST_W, LIST_H, COL_PANEL);
    gfx_draw_border(&g_win, LIST_X, LIST_Y, LIST_W, LIST_H, COL_BORDER);

    if (!g_disk_ok) {
        gfx_draw_text(&g_win, LIST_X + 20, LIST_Y + 68, "No /disk mounted", COL_MUTED, COL_PANEL);
    } else if (g_entry_count == 0) {
        gfx_draw_text(&g_win, LIST_X + 20, LIST_Y + 68, "No WAV/MP3 files found here", COL_MUTED, COL_PANEL);
    } else {
        for (int r = 0; r < LIST_ROWS; r++) {
            int idx = g_scroll + r;
            if (idx >= g_entry_count) break;
            int32_t ry = LIST_Y + 2 + r * ROW_H;
            int sel = (idx == g_sel_entry);
            uint32_t bg = sel ? COL_SEL : COL_PANEL;
            if (sel) {
                gfx_fill_rect(&g_win, LIST_X + 2, ry, LIST_W - 4, ROW_H, bg);
            }
            const struct file_entry *fe = &g_entries[idx];
            if (fe->type == VFS_TYPE_DIR) {
                char line[80];
                snprintf(line, sizeof(line), "[D] %s", fe->name);
                draw_clipped(LIST_X + 8, ry + 3, line, 60, COL_DIR, bg);
            } else {
                draw_clipped(LIST_X + 8, ry + 3, fe->name, 60, COL_TEXT, bg);
            }
        }
    }

    /* Status bar */
    gfx_fill_rect(&g_win, 0, 408, WIN_W, 32, COL_PANEL);
    gfx_fill_rect(&g_win, 0, 408, WIN_W, 1, COL_BORDER);
    draw_clipped(16, 416, g_status, 64, g_status_col, COL_PANEL);

    (void)win_present(g_win.id, NULL);
}

static void toggle_play_pause(void) {
    if (g_state == ST_PLAYING) {
        g_state = ST_PAUSED;
        if (g_audio >= 0) (void)audio_set_pause(g_audio, 1);
        set_status("Paused", COL_MUTED);
    } else if (g_state == ST_PAUSED) {
        g_state = ST_PLAYING;
        if (g_audio >= 0) (void)audio_set_pause(g_audio, 0);
        set_status("Playing", COL_OK);
    } else if (g_sel_entry >= 0 && g_sel_entry < g_entry_count) {
        start_track_entry(g_sel_entry);
    } else {
        int first = find_next_track(1);
        if (first >= 0) start_track_entry(first);
    }
}

int main(void) {
    (void)theme_get(&g_theme);
    struct brunos_sysinfo si;
    memset(&si, 0, sizeof(si));
    (void)sysinfo(&si);
    int32_t sw = (si.fb_width > 0) ? (int32_t)si.fb_width : 1024;
    int32_t sh = (si.fb_height > 0) ? (int32_t)si.fb_height : 768;

    int32_t wx = (sw - WIN_W) / 2;
    int32_t wy = (sh - TASKBAR_H - WIN_H) / 2;
    if (wx < 0) wx = 0;
    if (wy < 0) wy = 0;

    if (win_create(wx, wy, WIN_W, WIN_H, "Music Player", &g_win) != 0) {
        return 1;
    }

    g_audio_ok = audio_available();
    struct vfs_stat st;
    g_disk_ok = (stat("/disk", &st) == 0 && st.type == VFS_TYPE_DIR);
    if (g_disk_ok) {
        if (stat("/disk/Music", &st) == 0 && st.type == VFS_TYPE_DIR) {
            load_dir("/disk/Music");
        } else {
            load_dir("/disk");
        }
    }

    render();

    bool running = true;
    struct win_event ev;
    while (running) {
        bool dirty = false;

        /* Always pump audio even while minimized so playback never drops out! */
        pump_audio();

        if (g_state == ST_PLAYING && (g_pos_ms / 1000u) != g_last_ui_sec) {
            g_last_ui_sec = g_pos_ms / 1000u;
            dirty = true;
        }

        while (win_poll_event(g_win.id, &ev) == 1) {
            if (ev.type == WIN_EV_CLOSE) {
                running = false;
                break;
            } else if (ev.type == WIN_EV_KEY_DOWN) {
                if (ev.keycode == KEY_ESC) {
                    running = false;
                    break;
                } else if (ev.keycode == KEY_SPACE) {
                    toggle_play_pause();
                    dirty = true;
                } else if (ev.keycode == KEY_RIGHT && (ev.modifiers & KEY_MOD_CTRL)) {
                    int nxt = find_next_track(1);
                    if (nxt >= 0) start_track_entry(nxt);
                    dirty = true;
                } else if (ev.keycode == KEY_LEFT && (ev.modifiers & KEY_MOD_CTRL)) {
                    int prev = find_next_track(-1);
                    if (prev >= 0) start_track_entry(prev);
                    dirty = true;
                } else if (ev.keycode == KEY_LEFT) {
                    seek_by_ms(-5000);
                    dirty = true;
                } else if (ev.keycode == KEY_RIGHT) {
                    seek_by_ms(5000);
                    dirty = true;
                } else if (ev.keycode == KEY_UP) {
                    g_volume = (g_volume <= 90) ? (g_volume + 10) : 100;
                    if (g_audio >= 0) (void)audio_set_volume(g_audio, g_volume);
                    dirty = true;
                } else if (ev.keycode == KEY_DOWN) {
                    g_volume = (g_volume >= 10) ? (g_volume - 10) : 0;
                    if (g_audio >= 0) (void)audio_set_volume(g_audio, g_volume);
                    dirty = true;
                } else if (ev.keycode == KEY_N) {
                    int nxt = find_next_track(1);
                    if (nxt >= 0) start_track_entry(nxt);
                    dirty = true;
                } else if (ev.keycode == KEY_P) {
                    int prev = find_next_track(-1);
                    if (prev >= 0) start_track_entry(prev);
                    dirty = true;
                }
            } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
                int32_t mx = ev.mouse_x, my = ev.mouse_y;
                if (pt_in(mx, my, SEEK_X, SEEK_Y, SEEK_W, SEEK_H) && g_fmt != FMT_NONE) {
                    seek_to_ratio(mx - SEEK_X, SEEK_W);
                    dirty = true;
                } else if (pt_in(mx, my, 16, BTN_Y, 76, BTN_H)) {
                    int prev = find_next_track(-1);
                    if (prev >= 0) start_track_entry(prev);
                    dirty = true;
                } else if (pt_in(mx, my, 100, BTN_Y, 96, BTN_H)) {
                    toggle_play_pause();
                    dirty = true;
                } else if (pt_in(mx, my, 204, BTN_Y, 76, BTN_H)) {
                    int nxt = find_next_track(1);
                    if (nxt >= 0) start_track_entry(nxt);
                    dirty = true;
                } else if (pt_in(mx, my, 288, BTN_Y, 70, BTN_H)) {
                    close_track();
                    set_status("Stopped", COL_MUTED);
                    dirty = true;
                } else if (pt_in(mx, my, 370, BTN_Y + 3, 26, 26)) {
                    g_volume = (g_volume >= 10) ? (g_volume - 10) : 0;
                    if (g_audio >= 0) (void)audio_set_volume(g_audio, g_volume);
                    dirty = true;
                } else if (pt_in(mx, my, 494, BTN_Y + 3, 26, 26)) {
                    g_volume = (g_volume <= 90) ? (g_volume + 10) : 100;
                    if (g_audio >= 0) (void)audio_set_volume(g_audio, g_volume);
                    dirty = true;
                } else if (pt_in(mx, my, 400, BTN_Y + 3, 90, 26)) {
                    g_volume = ((mx - 400) * 100) / 90;
                    if (g_volume < 0) g_volume = 0;
                    if (g_volume > 100) g_volume = 100;
                    if (g_audio >= 0) (void)audio_set_volume(g_audio, g_volume);
                    dirty = true;
                } else if (g_disk_ok && pt_in(mx, my, 470, 214, 54, 26)) {
                    if (strcmp(g_dir, "/disk") != 0 && strlen(g_dir) > 5) {
                        char parent[VFS_PATH_MAX];
                        strncpy(parent, g_dir, sizeof(parent) - 1);
                        parent[sizeof(parent) - 1] = '\0';
                        char *sl = strrchr(parent, '/');
                        if (sl == NULL || sl <= parent + 4) strcpy(parent, "/disk");
                        else *sl = '\0';
                        load_dir(parent);
                        dirty = true;
                    }
                } else if (g_disk_ok && pt_in(mx, my, LIST_X, LIST_Y + 2, LIST_W, LIST_H - 4)) {
                    int r = (my - (LIST_Y + 2)) / ROW_H;
                    int idx = g_scroll + r;
                    if (r >= 0 && r < LIST_ROWS && idx < g_entry_count) {
                        uint64_t now = sys_uptime_ms();
                        int dbl = (g_last_click_idx == idx && (now - g_last_click_ms) < 500ULL);
                        g_last_click_idx = idx;
                        g_last_click_ms = now;
                        g_sel_entry = idx;
                        if (g_entries[idx].type == VFS_TYPE_DIR) {
                            char nextp[VFS_PATH_MAX];
                            snprintf(nextp, sizeof(nextp), "%s/%s", g_dir, g_entries[idx].name);
                            load_dir(nextp);
                            g_last_click_idx = -1;
                        } else if (dbl) {
                            start_track_entry(idx);
                            g_last_click_idx = -1;
                        }
                        dirty = true;
                    }
                }
            }
        }

        struct brunos_theme nt;
        if (theme_get(&nt) == 0 && nt.generation != g_theme.generation) {
            g_theme = nt;
            dirty = true;
        }
        if (dirty) {
            render();
        } else {
            sleep_ms(10);
        }
    }

    close_track();
    (void)win_destroy(g_win.id);
    return 0;
}
