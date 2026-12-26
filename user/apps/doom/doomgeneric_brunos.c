#include <brunos/fs.h>
#include <brunos/gui.h>
#include <brunos/syscall.h>
#include <brunos/sysinfo.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "doomgeneric.h"

extern unsigned char brunos_to_doom_key(uint32_t keycode, uint8_t ch);
extern void brunos_doom_set_sfx_vol(int vol);
extern void I_ShutdownSound(void);
extern int gametic;
extern void M_SaveDefaults(void);

#define KEY_QUEUE_SIZE 128u
#define KEY_QUEUE_MASK (KEY_QUEUE_SIZE - 1u)

struct doom_key_ev {
    unsigned char pressed;
    unsigned char key;
};

static struct win_info g_win;
static int g_win_created = 0;
static int g_scale = 2;
static uint32_t g_win_w = 640;
static uint32_t g_win_h = 400;

static struct doom_key_ev g_keyq[KEY_QUEUE_SIZE];
static uint32_t g_keyq_head = 0;
static uint32_t g_keyq_tail = 0;
static bool g_key_down[256];

static uint64_t g_fps_start_ms = 0;
static uint32_t g_fps_frames = 0;
static int g_fps_start_tic = 0;
static uint64_t g_last_present_ms = 0;
static uint32_t g_ticks_base = 0;

static void cleanup_window(void) {
    I_ShutdownSound();
    if (g_win_created) {
        g_win_created = 0;
        (void)win_destroy(g_win.id);
    }
}

static void keyq_push(int pressed, unsigned char key) {
    if (key == 0) {
        return;
    }
    uint32_t next = (g_keyq_head + 1u) & KEY_QUEUE_MASK;
    if (next == g_keyq_tail) {
        return;
    }
    g_keyq[g_keyq_head].pressed = (unsigned char)(pressed ? 1 : 0);
    g_keyq[g_keyq_head].key = key;
    g_keyq_head = next;
    g_key_down[key] = (pressed != 0);
}

static void release_all_keys(void) {
    int count = 0;
    for (int k = 1; k < 256; k++) {
        if (g_key_down[k]) {
            keyq_push(0, (unsigned char)k);
            count++;
        }
    }
    if (count > 0) {
        printf("[DOOM] Focus lost: released %d held key(s)\n", count);
    }
}

static void pump_events(void) {
    if (!g_win_created) {
        return;
    }
    struct win_event ev;
    while (win_poll_event(g_win.id, &ev) == 1) {
        switch (ev.type) {
        case WIN_EV_CLOSE:
            printf("[DOOM] Window close requested; saving defaults & exiting cleanly.\n");
            M_SaveDefaults();
            cleanup_window();
            exit(0);
        case WIN_EV_FOCUS_OUT:
            release_all_keys();
            break;
        case WIN_EV_KEY_DOWN: {
            unsigned char dk = brunos_to_doom_key(ev.keycode, ev.ch);
            if (dk != 0) {
                keyq_push(1, dk);
            }
            break;
        }
        case WIN_EV_KEY_UP: {
            unsigned char dk = brunos_to_doom_key(ev.keycode, ev.ch);
            if (dk != 0) {
                keyq_push(0, dk);
            }
            break;
        }
        default:
            break;
        }
    }
}

void DG_Init(void) {
    g_win_w = (uint32_t)(DOOMGENERIC_RESX * g_scale);
    g_win_h = (uint32_t)(DOOMGENERIC_RESY * g_scale);

    struct brunos_sysinfo info;
    memset(&info, 0, sizeof(info));
    (void)sysinfo(&info);

    int32_t sw = (info.fb_width > 0) ? (int32_t)info.fb_width : 1024;
    int32_t sh = (info.fb_height > 0) ? (int32_t)info.fb_height : 768;
    int32_t usable_h = sh - 38; /* taskbar */
    int32_t wx = (sw - (int32_t)g_win_w) / 2;
    int32_t wy = (usable_h - (int32_t)g_win_h - 28) / 2; /* titlebar */
    if (wx < 0) wx = 0;
    if (wy < 0) wy = 0;

    if (win_create(wx, wy, g_win_w, g_win_h, "DOOM", &g_win) < 0) {
        fprintf(stderr, "[DOOM] Failed to create %ux%u window\n", g_win_w, g_win_h);
        exit(1);
    }
    g_win_created = 1;
    atexit(cleanup_window);

    memset(g_key_down, 0, sizeof(g_key_down));
    g_keyq_head = 0;
    g_keyq_tail = 0;
    g_ticks_base = (uint32_t)sys_uptime_ms();
    g_fps_start_ms = sys_uptime_ms();
    g_fps_frames = 0;
    g_fps_start_tic = gametic;
    g_last_present_ms = 0;

    printf("[DOOM] Window created: %ux%u (scale=%dx)\n", g_win_w, g_win_h, g_scale);
}

void DG_DrawFrame(void) {
    if (!g_win_created || DG_ScreenBuffer == NULL) {
        return;
    }

    uint64_t now = sys_uptime_ms();
    if (g_last_present_ms != 0 && (now - g_last_present_ms) < 25ULL) {
        pump_events();
        return;
    }
    g_last_present_ms = now;

    const uint32_t *src = (const uint32_t *)DG_ScreenBuffer;
    uint32_t *dst = (uint32_t *)(uintptr_t)g_win.buffer;
    uint32_t dst_stride = g_win.pitch / 4u;

    if (g_scale == 1) {
        if (dst_stride == DOOMGENERIC_RESX) {
            memcpy(dst, src, (size_t)DOOMGENERIC_RESX * DOOMGENERIC_RESY * 4u);
        } else {
            for (uint32_t y = 0; y < DOOMGENERIC_RESY; y++) {
                memcpy(dst + y * dst_stride, src + y * DOOMGENERIC_RESX,
                       DOOMGENERIC_RESX * 4u);
            }
        }
    } else if (g_scale == 2) {
        const size_t row_bytes = (size_t)DOOMGENERIC_RESX * 2u * 4u;
        for (uint32_t y = 0; y < DOOMGENERIC_RESY; y++) {
            const uint32_t *srow = src + y * DOOMGENERIC_RESX;
            uint64_t *drow0 = (uint64_t *)(dst + (y * 2u) * dst_stride);
            for (uint32_t x = 0; x < DOOMGENERIC_RESX; x++) {
                uint64_t p = (uint64_t)srow[x];
                drow0[x] = p | (p << 32);
            }
            memcpy(dst + (y * 2u + 1u) * dst_stride, drow0, row_bytes);
        }
    } else {
        const size_t row_bytes = (size_t)DOOMGENERIC_RESX * 3u * 4u;
        for (uint32_t y = 0; y < DOOMGENERIC_RESY; y++) {
            const uint32_t *srow = src + y * DOOMGENERIC_RESX;
            uint32_t *drow0 = dst + (y * 3u) * dst_stride;
            for (uint32_t x = 0; x < DOOMGENERIC_RESX; x++) {
                uint32_t p = srow[x];
                drow0[x * 3u + 0u] = p;
                drow0[x * 3u + 1u] = p;
                drow0[x * 3u + 2u] = p;
            }
            memcpy(dst + (y * 3u + 1u) * dst_stride, drow0, row_bytes);
            memcpy(dst + (y * 3u + 2u) * dst_stride, drow0, row_bytes);
        }
    }

    (void)win_present(g_win.id, NULL);

    g_fps_frames++;
    uint64_t elapsed = now - g_fps_start_ms;
    if (elapsed >= 2000ULL) {
        int dtics = gametic - g_fps_start_tic;
        uint32_t fps_x10 = (uint32_t)(((uint64_t)g_fps_frames * 10000ULL) / elapsed);
        uint32_t tps_x10 = (dtics > 0) ? (uint32_t)(((uint64_t)dtics * 10000ULL) / elapsed) : 0u;
        printf("[DOOM] scale=%dx (%ux%u) fps=%u.%u tics=%u.%u (%u frames, %d tics / %lu ms)\n",
               g_scale, g_win_w, g_win_h,
               fps_x10 / 10u, fps_x10 % 10u,
               tps_x10 / 10u, tps_x10 % 10u,
               g_fps_frames, dtics, elapsed);
        g_fps_start_ms = now;
        g_fps_frames = 0;
        g_fps_start_tic = gametic;
    }

    pump_events();
}

void DG_SleepMs(uint32_t ms) {
    sleep_ms((uint64_t)ms);
}

uint32_t DG_GetTicksMs(void) {
    return (uint32_t)sys_uptime_ms() - g_ticks_base;
}

int DG_GetKey(int *pressed, unsigned char *key) {
    pump_events();
    if (g_keyq_tail == g_keyq_head) {
        return 0;
    }
    struct doom_key_ev ev = g_keyq[g_keyq_tail];
    g_keyq_tail = (g_keyq_tail + 1u) & KEY_QUEUE_MASK;
    *pressed = ev.pressed;
    *key = ev.key;
    return 1;
}

void DG_SetWindowTitle(const char *title) {
    if (title != NULL) {
        printf("[DOOM] Title: %s\n", title);
    }
}

int main(int argc, char **argv) {
    char *doom_argv[32];
    int doom_argc = 0;
    int has_iwad = 0;
    int has_config = 0;

    doom_argv[doom_argc++] = (argc > 0 && argv[0] != NULL) ? argv[0] : "doom";

    for (int i = 1; i < argc && doom_argc < 26; i++) {
        if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            int s = atoi(argv[++i]);
            if (s >= 1 && s <= 3) {
                g_scale = s;
            }
            continue;
        }
        if (strcmp(argv[i], "--sfx-vol") == 0 && i + 1 < argc) {
            brunos_doom_set_sfx_vol(atoi(argv[++i]));
            continue;
        }
        if (strcmp(argv[i], "-iwad") == 0) {
            has_iwad = 1;
        } else if (strcmp(argv[i], "-config") == 0) {
            has_config = 1;
        }
        doom_argv[doom_argc++] = argv[i];
    }

    struct vfs_stat dst;
    extern void brunos_set_doom_dir_disk(int use_disk);
    int use_disk = (stat("/disk", &dst) == 0);
    brunos_set_doom_dir_disk(use_disk);

    const char *cfg_dir = use_disk ? "/disk/doom" : "/doom";
    const char *cfg_file = use_disk ? "/disk/doom/default.cfg" : "/doom/default.cfg";
    (void)mkdir(cfg_dir);

    if (!has_iwad) {
        doom_argv[doom_argc++] = "-iwad";
        doom_argv[doom_argc++] = "/initrd/DOOM.WAD";
    }
    if (!has_config) {
        doom_argv[doom_argc++] = "-config";
        doom_argv[doom_argc++] = (char *)cfg_file;
    }
    doom_argv[doom_argc] = NULL;

    printf("[DOOM] Starting BrunOS 64 DOOM (scale=%dx, iwad=/initrd/DOOM.WAD, cfg=%s)\n",
           g_scale, cfg_file);
    doomgeneric_Create(doom_argc, doom_argv);

    for (;;) {
        doomgeneric_Tick();
    }
    return 0;
}
