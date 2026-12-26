#ifndef BRUNOS_DRIVERS_AC97_H
#define BRUNOS_DRIVERS_AC97_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AC97_SAMPLE_RATE  48000u
#define AC97_BUF_FRAMES   1024u /* 1024 stereo frames = 4096 bytes = 21.33 ms */

typedef void (*ac97_fill_fn_t)(int16_t *out_stereo, size_t frames);

void ac97_init(void);
bool ac97_present(void);
uint32_t ac97_sample_rate(void);
void ac97_start(void);
void ac97_service(ac97_fill_fn_t fill_cb);
uint64_t ac97_irq_count(void);

#endif
