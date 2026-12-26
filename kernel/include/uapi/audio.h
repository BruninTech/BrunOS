#ifndef BRUNOS_UAPI_AUDIO_H
#define BRUNOS_UAPI_AUDIO_H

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

#endif
