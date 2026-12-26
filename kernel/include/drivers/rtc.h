#ifndef BRUNOS_DRIVERS_RTC_H
#define BRUNOS_DRIVERS_RTC_H

#include <stdbool.h>
#include <stdint.h>
#include "uapi/time.h"

void rtc_init(void);
void rtc_load_config(void);
bool rtc_set_config(int32_t tz_offset_min, bool rtc_local);
int32_t rtc_tz_offset_min(void);
bool rtc_is_local(void);
void rtc_get_info(struct brunos_time_info *out);
void rtc_get_time(uint32_t *hh, uint32_t *mm, uint32_t *ss);

#endif
