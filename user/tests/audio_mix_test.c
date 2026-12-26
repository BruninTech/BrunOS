#include <brunos/audio.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#define PI2 6.28318530717958647692

/* Test simultaneous multi-stream kernel mixing & resampling:
 *   Stream A: 440 Hz sine, 44100 Hz, mono   S16LE
 *   Stream B: 660 Hz sine, 48000 Hz, stereo S16LE
 * Duration: 1.5 seconds. */
static int16_t g_buf_a[1024];        /* 1024 mono frames */
static int16_t g_buf_b[1024 * 2];    /* 1024 stereo frames */

int main(void) {
    if (!audio_available()) {
        printf("[AUDIO MIX] No audio device present.\n");
        return 1;
    }

    int sa = audio_open(44100, 1, 16);
    int sb = audio_open(48000, 2, 16);
    if (sa < 0 || sb < 0) {
        printf("[AUDIO MIX] audio_open failed (sa=%d sb=%d)\n", sa, sb);
        if (sa >= 0) audio_close(sa);
        if (sb >= 0) audio_close(sb);
        return 1;
    }

    (void)audio_set_volume(sa, 80);
    (void)audio_set_volume(sb, 80);
    printf("[AUDIO MIX] Playing 440Hz (44100 mono) + 660Hz (48000 stereo)\n");

    const uint32_t total_a = 44100u * 3u / 2u; /* 1.5s */
    const uint32_t total_b = 48000u * 3u / 2u; /* 1.5s */
    uint32_t pos_a = 0, pos_b = 0;

    while (pos_a < total_a || pos_b < total_b) {
        if (pos_a < total_a) {
            int64_t qa = audio_get_queued(sa);
            if (qa >= 0 && qa < 24576) {
                uint32_t n = total_a - pos_a;
                if (n > 1024u) n = 1024u;
                for (uint32_t i = 0; i < n; i++) {
                    double t = (double)(pos_a + i) / 44100.0;
                    g_buf_a[i] = (int16_t)(sin(PI2 * 440.0 * t) * 14000.0);
                }
                int64_t w = audio_write(sa, g_buf_a, (size_t)n * 2u);
                if (w > 0) pos_a += (uint32_t)(w / 2);
            }
        }
        if (pos_b < total_b) {
            int64_t qb = audio_get_queued(sb);
            if (qb >= 0 && qb < 49152) {
                uint32_t n = total_b - pos_b;
                if (n > 1024u) n = 1024u;
                for (uint32_t i = 0; i < n; i++) {
                    double t = (double)(pos_b + i) / 48000.0;
                    int16_t v = (int16_t)(sin(PI2 * 660.0 * t) * 14000.0);
                    g_buf_b[i * 2u + 0u] = v;
                    g_buf_b[i * 2u + 1u] = v;
                }
                int64_t w = audio_write(sb, g_buf_b, (size_t)n * 4u);
                if (w > 0) pos_b += (uint32_t)(w / 4);
            }
        }
        sleep_ms(5);
    }

    /* Let tail drain smoothly before closing streams. */
    while (audio_get_queued(sa) > 0 || audio_get_queued(sb) > 0) {
        sleep_ms(10);
    }
    sleep_ms(120);

    (void)audio_close(sa);
    (void)audio_close(sb);
    printf("[AUDIO MIX] Done.\n");
    return 0;
}
