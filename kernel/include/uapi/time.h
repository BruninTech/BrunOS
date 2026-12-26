#ifndef BRUNOS_UAPI_TIME_H
#define BRUNOS_UAPI_TIME_H

#include <stdint.h>

#define TIME_OP_GET 0u
#define TIME_OP_SET 1u

#define TIME_TZ_MIN_OFFSET (-720) /* UTC-12:00 */
#define TIME_TZ_MAX_OFFSET (840)  /* UTC+14:00 */
#define TIME_TZ_DEFAULT    (-180) /* UTC-03:00 */

struct brunos_time_info {
    uint32_t year;
    uint32_t month;
    uint32_t day;
    uint32_t hour;
    uint32_t minute;
    uint32_t second;
    uint32_t weekday;       /* 0=Sun..6=Sat */
    int32_t  tz_offset_min; /* minutes from UTC, default -180 (UTC-3) */
    uint32_t rtc_local;     /* 0 = hardware RTC is UTC, 1 = hardware RTC is local time */
    uint32_t hw_year;
    uint32_t hw_month;
    uint32_t hw_day;
    uint32_t hw_hour;
    uint32_t hw_minute;
    uint32_t hw_second;
};

#endif
