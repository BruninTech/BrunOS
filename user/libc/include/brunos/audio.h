#ifndef BRUNOS_USER_AUDIO_H
#define BRUNOS_USER_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#define AUDIO_CTL_SET_VOL        1u
#define AUDIO_CTL_SET_PAUSE      2u
#define AUDIO_CTL_FLUSH          3u
#define AUDIO_CTL_GET_QUEUED     4u
#define AUDIO_CTL_SET_MASTER_VOL 5u
#define AUDIO_CTL_GET_MASTER_VOL 6u
#define AUDIO_CTL_GET_INFO       7u

#define AUDIO_MAX_WRITE_BYTES    65536u

struct audio_params {
    uint32_t sample_rate;
    uint8_t  channels;
    uint8_t  bits;
    uint16_t reserved;
};

int     audio_available(void);
int     audio_open(uint32_t sample_rate, uint8_t channels, uint8_t bits);
int64_t audio_write(int handle, const void *data, size_t bytes);
int64_t audio_write_blocking(int handle, const void *data, size_t bytes);
int64_t audio_set_volume(int handle, int vol);
int64_t audio_set_pause(int handle, int paused);
int64_t audio_flush(int handle);
int64_t audio_get_queued(int handle);
int64_t audio_set_master_volume(int vol);
int64_t audio_get_master_volume(void);
int64_t audio_close(int handle);

#endif
