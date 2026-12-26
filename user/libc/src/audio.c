#include "brunos/audio.h"
#include "brunos/syscall.h"

int audio_available(void) {
    return (sys_audio_ctl(-1, AUDIO_CTL_GET_INFO, 0) > 0) ? 1 : 0;
}

int audio_open(uint32_t sample_rate, uint8_t channels, uint8_t bits) {
    struct audio_params p;
    p.sample_rate = sample_rate;
    p.channels = channels;
    p.bits = bits;
    p.reserved = 0;
    return (int)sys_audio_open(&p);
}

int64_t audio_write(int handle, const void *data, size_t bytes) {
    if (bytes > AUDIO_MAX_WRITE_BYTES) {
        bytes = AUDIO_MAX_WRITE_BYTES;
    }
    return sys_audio_write(handle, data, bytes);
}

int64_t audio_write_blocking(int handle, const void *data, size_t bytes) {
    const uint8_t *p = (const uint8_t *)data;
    size_t sent = 0;
    while (sent < bytes) {
        size_t chunk = bytes - sent;
        if (chunk > 16384u) chunk = 16384u;
        int64_t w = sys_audio_write(handle, p + sent, chunk);
        if (w > 0) {
            sent += (size_t)w;
        } else if (w == -BRUNOS_EAGAIN) {
            sys_sleep_ms(5);
        } else {
            return (sent > 0) ? (int64_t)sent : w;
        }
    }
    return (int64_t)sent;
}

int64_t audio_set_volume(int handle, int vol) {
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    return sys_audio_ctl(handle, AUDIO_CTL_SET_VOL, (uint64_t)vol);
}

int64_t audio_set_pause(int handle, int paused) {
    return sys_audio_ctl(handle, AUDIO_CTL_SET_PAUSE, (uint64_t)(paused ? 1 : 0));
}

int64_t audio_flush(int handle) {
    return sys_audio_ctl(handle, AUDIO_CTL_FLUSH, 0);
}

int64_t audio_get_queued(int handle) {
    return sys_audio_ctl(handle, AUDIO_CTL_GET_QUEUED, 0);
}

int64_t audio_set_master_volume(int vol) {
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    return sys_audio_ctl(-1, AUDIO_CTL_SET_MASTER_VOL, (uint64_t)vol);
}

int64_t audio_get_master_volume(void) {
    return sys_audio_ctl(-1, AUDIO_CTL_GET_MASTER_VOL, 0);
}

int64_t audio_close(int handle) {
    return sys_audio_close(handle);
}
