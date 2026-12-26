#include <brunos/audio.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "doomtype.h"
#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"

#define DOOM_SND_RATE     22050u
#define DOOM_SND_CHANNELS 16
#define DOOM_SND_CHUNK    512u /* 512 stereo frames = 2048 bytes (~23.2 ms) */
#define DOOM_SND_TARGET_Q (DOOM_SND_CHUNK * 4u * 3u) /* ~70 ms queued */

struct sfx_channel {
    bool           active;
    const uint8_t *samples;   /* 8-bit unsigned PCM (0..255, silence=128) */
    uint32_t       length;
    uint64_t       pos_fp;    /* 16.16 fixed-point position */
    uint64_t       step_fp;   /* 16.16 fixed-point src samples per out frame */
    int32_t        vol_l;     /* 0..127 */
    int32_t        vol_r;     /* 0..127 */
};

static int g_audio_handle = -1;
static int g_sfx_vol = 80; /* 0..100 user launcher volume */
static bool g_use_prefix = true;
static struct sfx_channel g_chans[DOOM_SND_CHANNELS];
static int16_t g_mix_out[DOOM_SND_CHUNK * 2u];
static int32_t g_mix_acc[DOOM_SND_CHUNK * 2u];

static snddevice_t g_sound_devices[] = {
    SNDDEVICE_SB,
};

void brunos_doom_set_sfx_vol(int vol) {
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    g_sfx_vol = vol;
    if (g_audio_handle >= 0) {
        (void)audio_set_volume(g_audio_handle, g_sfx_vol);
    }
}

static void calc_stereo_vols(int vol, int sep, int32_t *out_l, int32_t *out_r) {
    if (vol < 0) vol = 0;
    if (vol > 127) vol = 127;
    if (sep < 0) sep = 0;
    if (sep > 254) sep = 254;
    /* Quadratic-ish pan matching DOOM's stereo separation curve */
    *out_l = (vol * (254 - sep)) / 254;
    *out_r = (vol * sep) / 254;
    /* Keep center-panned sounds at strong level */
    if (sep >= 112 && sep <= 144) {
        *out_l = (vol * 3) / 4;
        *out_r = (vol * 3) / 4;
    }
}

static boolean brunos_snd_init(boolean use_sfx_prefix) {
    g_use_prefix = (use_sfx_prefix != false);
    memset(g_chans, 0, sizeof(g_chans));

    if (!audio_available()) {
        printf("[DOOM SFX] No audio device available; running silently.\n");
        return false;
    }

    g_audio_handle = audio_open(DOOM_SND_RATE, 2, 16);
    if (g_audio_handle < 0) {
        printf("[DOOM SFX] audio_open failed (%d); running silently.\n", g_audio_handle);
        return false;
    }
    (void)audio_set_volume(g_audio_handle, g_sfx_vol);
    printf("[DOOM SFX] Initialized (%u Hz stereo S16, vol=%d%%, handle=%d)\n",
           DOOM_SND_RATE, g_sfx_vol, g_audio_handle);
    return true;
}

static void brunos_snd_shutdown(void) {
    memset(g_chans, 0, sizeof(g_chans));
    if (g_audio_handle >= 0) {
        (void)audio_close(g_audio_handle);
        g_audio_handle = -1;
    }
}

static int brunos_snd_get_lump(sfxinfo_t *sfxinfo) {
    char namebuf[16];
    if (sfxinfo == NULL) {
        return -1;
    }
    if (sfxinfo->link != NULL) {
        sfxinfo = sfxinfo->link;
    }
    if (g_use_prefix) {
        snprintf(namebuf, sizeof(namebuf), "ds%s", sfxinfo->name);
    } else {
        snprintf(namebuf, sizeof(namebuf), "%s", sfxinfo->name);
    }
    int lump = W_CheckNumForName(namebuf);
    if (lump < 0) {
        return W_CheckNumForName("dspistol");
    }
    return lump;
}

static void brunos_snd_update_params(int channel, int vol, int sep) {
    if (channel < 0 || channel >= DOOM_SND_CHANNELS) return;
    calc_stereo_vols(vol, sep, &g_chans[channel].vol_l, &g_chans[channel].vol_r);
}

static int brunos_snd_start(sfxinfo_t *sfxinfo, int channel, int vol, int sep) {
    if (g_audio_handle < 0 || sfxinfo == NULL ||
        channel < 0 || channel >= DOOM_SND_CHANNELS) {
        return -1;
    }

    int lumpnum = sfxinfo->lumpnum;
    if (lumpnum < 0) {
        lumpnum = brunos_snd_get_lump(sfxinfo);
    }
    if (lumpnum < 0) {
        return -1;
    }

    int lumplen = W_LumpLength(lumpnum);
    if (lumplen < 8) {
        return -1;
    }

    const uint8_t *data = (const uint8_t *)W_CacheLumpNum(lumpnum, PU_STATIC);
    if (data == NULL) {
        return -1;
    }

    /* DOOM DMX format: u16 format (3), u16 samplerate, u32 sample_count */
    uint16_t format = (uint16_t)data[0] | ((uint16_t)data[1] << 8);
    uint16_t rate   = (uint16_t)data[2] | ((uint16_t)data[3] << 8);
    uint32_t count  = (uint32_t)data[4] |
                      ((uint32_t)data[5] << 8) |
                      ((uint32_t)data[6] << 16) |
                      ((uint32_t)data[7] << 24);

    if (format != 3u || rate == 0 || count == 0) {
        return -1;
    }
    if (count > (uint32_t)(lumplen - 8)) {
        count = (uint32_t)(lumplen - 8);
    }

    const uint8_t *pcm = data + 8;
    /* DMX lumps include 16 bytes of lead/trail padding when count > 32. */
    if (count > 32u) {
        pcm += 16;
        count -= 32u;
    }

    struct sfx_channel *c = &g_chans[channel];
    c->samples = pcm;
    c->length = count;
    c->pos_fp = 0;
    c->step_fp = ((uint64_t)rate << 16) / (uint64_t)DOOM_SND_RATE;
    if (c->step_fp == 0) c->step_fp = 1;
    calc_stereo_vols(vol, sep, &c->vol_l, &c->vol_r);
    c->active = true;
    return channel;
}

static void brunos_snd_stop(int channel) {
    if (channel < 0 || channel >= DOOM_SND_CHANNELS) return;
    g_chans[channel].active = false;
}

static boolean brunos_snd_is_playing(int channel) {
    if (channel < 0 || channel >= DOOM_SND_CHANNELS) return false;
    return g_chans[channel].active ? true : false;
}

static void brunos_snd_update(void) {
    if (g_audio_handle < 0) return;

    int64_t queued = audio_get_queued(g_audio_handle);
    if (queued < 0) return;

    while ((uint64_t)queued < (uint64_t)DOOM_SND_TARGET_Q) {
        memset(g_mix_acc, 0, sizeof(g_mix_acc));
        for (int i = 0; i < DOOM_SND_CHANNELS; i++) {
            struct sfx_channel *c = &g_chans[i];
            if (!c->active || c->samples == NULL) continue;

            for (uint32_t f = 0; f < DOOM_SND_CHUNK; f++) {
                uint32_t idx = (uint32_t)(c->pos_fp >> 16);
                if (idx >= c->length) {
                    c->active = false;
                    break;
                }
                int32_t s = ((int32_t)c->samples[idx] - 128) * 256;
                if (idx + 1u < c->length) {
                    int32_t s2 = ((int32_t)c->samples[idx + 1u] - 128) * 256;
                    int32_t frac = (int32_t)(c->pos_fp & 0xFFFFu);
                    s += ((s2 - s) * frac) >> 16;
                }
                g_mix_acc[f * 2u + 0u] += (s * c->vol_l) / 127;
                g_mix_acc[f * 2u + 1u] += (s * c->vol_r) / 127;
                c->pos_fp += c->step_fp;
            }
        }

        for (uint32_t i = 0; i < DOOM_SND_CHUNK * 2u; i++) {
            int32_t v = g_mix_acc[i];
            if (v > 32767) v = 32767;
            else if (v < -32768) v = -32768;
            g_mix_out[i] = (int16_t)v;
        }

        int64_t w = audio_write(g_audio_handle, g_mix_out, sizeof(g_mix_out));
        if (w <= 0) break;
        queued += w;
    }
}

sound_module_t DG_sound_module = {
    .sound_devices     = g_sound_devices,
    .num_sound_devices = 1,
    .Init              = brunos_snd_init,
    .Shutdown          = brunos_snd_shutdown,
    .GetSfxLumpNum     = brunos_snd_get_lump,
    .Update            = brunos_snd_update,
    .UpdateSoundParams = brunos_snd_update_params,
    .StartSound        = brunos_snd_start,
    .StopSound         = brunos_snd_stop,
    .SoundIsPlaying    = brunos_snd_is_playing,
    .CacheSounds       = NULL,
};
