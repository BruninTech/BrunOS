#include "audio/mixer.h"

#include "arch/spinlock.h"
#include "drivers/ac97.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "proc/sched.h"
#include "uapi/syscall.h"

#define AUDIO_MAX_STREAMS 8
#define AUDIO_RING_FRAMES 16384u /* 16384 stereo frames = 65536 bytes (~341 ms at 48 kHz) */
#define AUDIO_RING_MASK   (AUDIO_RING_FRAMES - 1u)

struct audio_stream {
    bool     used;
    bool     paused;
    uint64_t owner_tid;
    uint32_t sample_rate;
    uint8_t  channels;
    uint8_t  bits;
    int32_t  vol;         /* 0..100 */
    uint64_t step_fp;     /* 16.16 fixed-point src frames per hw frame */
    uint64_t frac_fp;     /* fractional position in [0, 65535] */
    int16_t  cur_l;
    int16_t  cur_r;
    int16_t  next_l;
    int16_t  next_r;
    bool     has_cur;
    bool     has_next;
    int16_t *ring;        /* AUDIO_RING_FRAMES * 2 int16 samples */
    uint32_t head;        /* write frame index */
    uint32_t tail;        /* read frame index */
    uint32_t count;       /* queued frames */
};

static spinlock_t g_mixer_lock = SPINLOCK_INIT;
static struct audio_stream g_streams[AUDIO_MAX_STREAMS];
static int32_t g_master_vol = 100;
static uint32_t g_hw_rate = AC97_SAMPLE_RATE;
static int32_t g_mix_buf[AC97_BUF_FRAMES * 2u];
static bool g_thread_started = false;

static bool stream_pop_frame_locked(struct audio_stream *s, int16_t *l, int16_t *r) {
    if (s->count == 0) {
        return false;
    }
    *l = s->ring[s->tail * 2u + 0u];
    *r = s->ring[s->tail * 2u + 1u];
    s->tail = (s->tail + 1u) & AUDIO_RING_MASK;
    s->count--;
    return true;
}

static void audio_mixer_fill(int16_t *out_stereo, size_t frames) {
    if (frames > AC97_BUF_FRAMES) {
        frames = AC97_BUF_FRAMES;
    }
    size_t samples = frames * 2u;
    memset(g_mix_buf, 0, samples * sizeof(int32_t));

    uint64_t irq = spin_lock_irqsave(&g_mixer_lock);
    int32_t master = g_master_vol;

    for (int i = 0; i < AUDIO_MAX_STREAMS; i++) {
        struct audio_stream *s = &g_streams[i];
        if (!s->used || s->paused || s->ring == NULL) {
            continue;
        }
        int32_t gain = (s->vol * master) / 100; /* 0..100 */
        if (gain <= 0) {
            /* Still drain stream so playback timeline progresses smoothly. */
            for (size_t f = 0; f < frames; f++) {
                if (!s->has_cur && !stream_pop_frame_locked(s, &s->cur_l, &s->cur_r)) break;
                s->has_cur = true;
                while (s->frac_fp >= 65536ULL) {
                    s->frac_fp -= 65536ULL;
                    if (!s->has_next && !stream_pop_frame_locked(s, &s->next_l, &s->next_r)) {
                        s->has_cur = false;
                        break;
                    }
                    s->cur_l = s->next_l;
                    s->cur_r = s->next_r;
                    s->has_next = false;
                }
                s->frac_fp += s->step_fp;
            }
            continue;
        }

        for (size_t f = 0; f < frames; f++) {
            if (!s->has_cur) {
                if (!stream_pop_frame_locked(s, &s->cur_l, &s->cur_r)) {
                    break;
                }
                s->has_cur = true;
            }
            if (!s->has_next) {
                if (stream_pop_frame_locked(s, &s->next_l, &s->next_r)) {
                    s->has_next = true;
                }
            }

            int32_t sl = s->cur_l;
            int32_t sr = s->cur_r;
            if (s->has_next && s->frac_fp > 0) {
                int32_t frac = (int32_t)(s->frac_fp & 0xFFFFu);
                sl += ((int32_t)(s->next_l - s->cur_l) * frac) >> 16;
                sr += ((int32_t)(s->next_r - s->cur_r) * frac) >> 16;
            }

            g_mix_buf[f * 2u + 0u] += (sl * gain) / 100;
            g_mix_buf[f * 2u + 1u] += (sr * gain) / 100;

            s->frac_fp += s->step_fp;
            while (s->frac_fp >= 65536ULL) {
                s->frac_fp -= 65536ULL;
                if (s->has_next) {
                    s->cur_l = s->next_l;
                    s->cur_r = s->next_r;
                    s->has_next = false;
                    if (stream_pop_frame_locked(s, &s->next_l, &s->next_r)) {
                        s->has_next = true;
                    }
                } else if (stream_pop_frame_locked(s, &s->cur_l, &s->cur_r)) {
                    s->has_cur = true;
                } else {
                    s->has_cur = false;
                    s->frac_fp = 0;
                    break;
                }
            }
        }
    }
    spin_unlock_irqrestore(&g_mixer_lock, irq);

    for (size_t i = 0; i < samples; i++) {
        int32_t v = g_mix_buf[i];
        if (v > 32767) v = 32767;
        else if (v < -32768) v = -32768;
        out_stereo[i] = (int16_t)v;
    }
}

static void audio_mixer_thread(void *arg) {
    (void)arg;
    for (;;) {
        ac97_service(audio_mixer_fill);
        thread_sleep_ms(5);
    }
}

void audio_mixer_init(void) {
    memset(g_streams, 0, sizeof(g_streams));
    g_master_vol = 100;
    g_hw_rate = ac97_present() ? ac97_sample_rate() : AC97_SAMPLE_RATE;
    g_thread_started = false;
}

void audio_mixer_start_thread(void) {
    if (!ac97_present() || g_thread_started) {
        return;
    }
    ac97_start();
    if (thread_create("audio_mixer", audio_mixer_thread, NULL) != UINT64_MAX) {
        g_thread_started = true;
    }
}

int64_t audio_open(uint64_t owner_tid, const struct audio_params *params) {
    if (params == NULL) return -BRUNOS_EINVAL;
    if (params->bits != 16u || (params->channels != 1u && params->channels != 2u) ||
        params->sample_rate < 8000u || params->sample_rate > 96000u) {
        return -BRUNOS_EINVAL;
    }
    if (!ac97_present()) {
        return -BRUNOS_ENOENT;
    }

    int16_t *ring = (int16_t *)kmalloc((size_t)AUDIO_RING_FRAMES * 2u * sizeof(int16_t));
    if (ring == NULL) {
        return -BRUNOS_ENOMEM;
    }
    memset(ring, 0, (size_t)AUDIO_RING_FRAMES * 2u * sizeof(int16_t));

    uint64_t irq = spin_lock_irqsave(&g_mixer_lock);
    int slot = -1;
    for (int i = 0; i < AUDIO_MAX_STREAMS; i++) {
        if (!g_streams[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        spin_unlock_irqrestore(&g_mixer_lock, irq);
        kfree(ring);
        return -BRUNOS_ENOMEM;
    }

    struct audio_stream *s = &g_streams[slot];
    memset(s, 0, sizeof(*s));
    s->used = true;
    s->paused = false;
    s->owner_tid = owner_tid;
    s->sample_rate = params->sample_rate;
    s->channels = params->channels;
    s->bits = params->bits;
    s->vol = 100;
    s->step_fp = ((uint64_t)params->sample_rate << 16) / (uint64_t)g_hw_rate;
    if (s->step_fp == 0) s->step_fp = 1;
    s->ring = ring;
    spin_unlock_irqrestore(&g_mixer_lock, irq);
    return (int64_t)slot;
}

int64_t audio_write(uint64_t owner_tid, int handle, const void *data, size_t bytes) {
    if (handle < 0 || handle >= AUDIO_MAX_STREAMS) return -BRUNOS_EBADF;
    if (data == NULL || bytes == 0) return 0;

    uint64_t irq = spin_lock_irqsave(&g_mixer_lock);
    struct audio_stream *s = &g_streams[handle];
    if (!s->used || s->ring == NULL) {
        spin_unlock_irqrestore(&g_mixer_lock, irq);
        return -BRUNOS_EBADF;
    }
    if (s->owner_tid != owner_tid) {
        spin_unlock_irqrestore(&g_mixer_lock, irq);
        return -BRUNOS_EACCES;
    }

    size_t frame_bytes = (size_t)s->channels * 2u;
    size_t in_frames = bytes / frame_bytes;
    size_t free_frames = (size_t)(AUDIO_RING_FRAMES - s->count);
    if (free_frames == 0) {
        spin_unlock_irqrestore(&g_mixer_lock, irq);
        return -BRUNOS_EAGAIN;
    }
    size_t take = (in_frames < free_frames) ? in_frames : free_frames;
    const int16_t *src = (const int16_t *)data;

    if (s->channels == 1u) {
        for (size_t i = 0; i < take; i++) {
            int16_t m = src[i];
            s->ring[s->head * 2u + 0u] = m;
            s->ring[s->head * 2u + 1u] = m;
            s->head = (s->head + 1u) & AUDIO_RING_MASK;
        }
    } else {
        for (size_t i = 0; i < take; i++) {
            s->ring[s->head * 2u + 0u] = src[i * 2u + 0u];
            s->ring[s->head * 2u + 1u] = src[i * 2u + 1u];
            s->head = (s->head + 1u) & AUDIO_RING_MASK;
        }
    }
    s->count += (uint32_t)take;
    spin_unlock_irqrestore(&g_mixer_lock, irq);
    return (int64_t)(take * frame_bytes);
}

int64_t audio_ctl(uint64_t owner_tid, int handle, uint32_t cmd, uint64_t arg) {
    if (cmd == AUDIO_CTL_GET_INFO) {
        return ac97_present() ? 1 : 0;
    }
    if (cmd == AUDIO_CTL_SET_MASTER_VOL) {
        int32_t v = (int32_t)arg;
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        uint64_t irq = spin_lock_irqsave(&g_mixer_lock);
        g_master_vol = v;
        spin_unlock_irqrestore(&g_mixer_lock, irq);
        return 0;
    }
    if (cmd == AUDIO_CTL_GET_MASTER_VOL) {
        uint64_t irq = spin_lock_irqsave(&g_mixer_lock);
        int32_t v = g_master_vol;
        spin_unlock_irqrestore(&g_mixer_lock, irq);
        return (int64_t)v;
    }

    if (handle < 0 || handle >= AUDIO_MAX_STREAMS) return -BRUNOS_EBADF;

    uint64_t irq = spin_lock_irqsave(&g_mixer_lock);
    struct audio_stream *s = &g_streams[handle];
    if (!s->used) {
        spin_unlock_irqrestore(&g_mixer_lock, irq);
        return -BRUNOS_EBADF;
    }
    if (s->owner_tid != owner_tid) {
        spin_unlock_irqrestore(&g_mixer_lock, irq);
        return -BRUNOS_EACCES;
    }

    int64_t ret = 0;
    switch (cmd) {
    case AUDIO_CTL_SET_VOL: {
        int32_t v = (int32_t)arg;
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        s->vol = v;
        break;
    }
    case AUDIO_CTL_SET_PAUSE:
        s->paused = (arg != 0);
        break;
    case AUDIO_CTL_FLUSH:
        s->head = 0;
        s->tail = 0;
        s->count = 0;
        s->frac_fp = 0;
        s->has_cur = false;
        s->has_next = false;
        break;
    case AUDIO_CTL_GET_QUEUED:
        ret = (int64_t)((uint64_t)s->count * (uint64_t)s->channels * 2ULL);
        break;
    default:
        ret = -BRUNOS_EINVAL;
        break;
    }
    spin_unlock_irqrestore(&g_mixer_lock, irq);
    return ret;
}

int64_t audio_close(uint64_t owner_tid, int handle) {
    if (handle < 0 || handle >= AUDIO_MAX_STREAMS) return -BRUNOS_EBADF;

    int16_t *ring_to_free = NULL;
    uint64_t irq = spin_lock_irqsave(&g_mixer_lock);
    struct audio_stream *s = &g_streams[handle];
    if (!s->used) {
        spin_unlock_irqrestore(&g_mixer_lock, irq);
        return -BRUNOS_EBADF;
    }
    if (s->owner_tid != owner_tid) {
        spin_unlock_irqrestore(&g_mixer_lock, irq);
        return -BRUNOS_EACCES;
    }
    ring_to_free = s->ring;
    memset(s, 0, sizeof(*s));
    spin_unlock_irqrestore(&g_mixer_lock, irq);

    if (ring_to_free != NULL) {
        kfree(ring_to_free);
    }
    return 0;
}

void audio_cleanup_process(uint64_t owner_tid) {
    int16_t *to_free[AUDIO_MAX_STREAMS];
    int nfree = 0;

    uint64_t irq = spin_lock_irqsave(&g_mixer_lock);
    for (int i = 0; i < AUDIO_MAX_STREAMS; i++) {
        if (g_streams[i].used && g_streams[i].owner_tid == owner_tid) {
            if (g_streams[i].ring != NULL) {
                to_free[nfree++] = g_streams[i].ring;
            }
            memset(&g_streams[i], 0, sizeof(g_streams[i]));
        }
    }
    spin_unlock_irqrestore(&g_mixer_lock, irq);

    for (int i = 0; i < nfree; i++) {
        kfree(to_free[i]);
    }
}
