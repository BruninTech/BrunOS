#ifndef BRUNOS_USER_BRUNOS_TIME_H
#define BRUNOS_USER_BRUNOS_TIME_H

#include <stdint.h>

#define TIME_OP_GET 0u
#define TIME_OP_SET 1u

#define TIME_TZ_MIN_OFFSET (-720)
#define TIME_TZ_MAX_OFFSET (840)
#define TIME_TZ_DEFAULT    (-180)

struct brunos_time_info {
    uint32_t year;
    uint32_t month;
    uint32_t day;
    uint32_t hour;
    uint32_t minute;
    uint32_t second;
    uint32_t weekday;
    int32_t  tz_offset_min;
    uint32_t rtc_local;
    uint32_t hw_year;
    uint32_t hw_month;
    uint32_t hw_day;
    uint32_t hw_hour;
    uint32_t hw_minute;
    uint32_t hw_second;
};

int64_t time_get(struct brunos_time_info *out);
int64_t time_set(int32_t tz_offset_min, uint32_t rtc_local);

#endif
