#include <brunos/time.h>

#include <brunos/syscall.h>
#include <stddef.h>

int64_t time_get(struct brunos_time_info *out) {
    if (out == NULL) {
        return -14;
    }
    return sys_time_ctl(TIME_OP_GET, out);
}

int64_t time_set(int32_t tz_offset_min, uint32_t rtc_local) {
    struct brunos_time_info req;
    req.year = 0;
    req.month = 0;
    req.day = 0;
    req.hour = 0;
    req.minute = 0;
    req.second = 0;
    req.weekday = 0;
    req.tz_offset_min = tz_offset_min;
    req.rtc_local = rtc_local ? 1u : 0u;
    req.hw_year = 0;
    req.hw_month = 0;
    req.hw_day = 0;
    req.hw_hour = 0;
    req.hw_minute = 0;
    req.hw_second = 0;
    return sys_time_ctl(TIME_OP_SET, &req);
}
