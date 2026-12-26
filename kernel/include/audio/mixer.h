#ifndef BRUNOS_AUDIO_MIXER_H
#define BRUNOS_AUDIO_MIXER_H

#include <stddef.h>
#include <stdint.h>
#include "uapi/audio.h"

void    audio_mixer_init(void);
void    audio_mixer_start_thread(void);

int64_t audio_open(uint64_t owner_tid, const struct audio_params *params);
int64_t audio_write(uint64_t owner_tid, int handle, const void *data, size_t bytes);
int64_t audio_ctl(uint64_t owner_tid, int handle, uint32_t cmd, uint64_t arg);
int64_t audio_close(uint64_t owner_tid, int handle);
void    audio_cleanup_process(uint64_t owner_tid);

#endif
