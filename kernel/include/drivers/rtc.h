#ifndef BRUNOS_DRIVERS_RTC_H
#define BRUNOS_DRIVERS_RTC_H

#include <stdint.h>

void rtc_init(void);
void rtc_get_time(uint32_t *hh, uint32_t *mm, uint32_t *ss);

#endif
