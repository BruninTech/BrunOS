#include "drivers/rtc.h"

#include "arch/io.h"
#include "arch/spinlock.h"
#include "drivers/pit.h"
#include "fs/vfs.h"
#include "lib/kprintf.h"
#include "lib/string.h"

#define CMOS_ADDR      0x70u
#define CMOS_DATA      0x71u
#define CMOS_MAX_POLL  100000u

static spinlock_t g_rtc_lock = SPINLOCK_INIT;
static int64_t g_base_hw_epoch = 0;
static uint64_t g_base_uptime_ms = 0;
static int32_t g_tz_offset_min = TIME_TZ_DEFAULT; /* UTC-03:00 */
static bool g_rtc_local = false;                    /* default: hardware clock is UTC */

static uint8_t cmos_read(uint8_t reg) {
    outb(CMOS_ADDR, reg);
    return inb(CMOS_DATA);
}

static bool cmos_wait_not_uip(void) {
    for (uint32_t i = 0; i < CMOS_MAX_POLL; i++) {
        if ((cmos_read(0x0Au) & 0x80u) == 0) {
            return true;
        }
        __asm__ volatile("pause");
    }
    return false;
}

static uint8_t bcd_to_bin(uint8_t v) {
    return (uint8_t)((v & 0x0Fu) + ((v >> 4) * 10u));
}

static bool is_leap_year(int64_t y) {
    return ((y % 4 == 0) && (y % 100 != 0)) || (y % 400 == 0);
}

static uint32_t days_in_month(int64_t y, uint32_t m) {
    static const uint32_t dim[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    if (m < 1u || m > 12u) return 30u;
    if (m == 2u && is_leap_year(y)) return 29u;
    return dim[m - 1u];
}

/* Howard Hinnant's civil-from-days / days-from-civil Gregorian conversion. */
static int64_t days_from_civil(int64_t y, uint32_t m, uint32_t d) {
    y -= (m <= 2u) ? 1 : 0;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    uint64_t yoe = (uint64_t)(y - era * 400);
    uint64_t doy = (153u * (m + (m > 2u ? -3 : 9)) + 2u) / 5u + d - 1u;
    uint64_t doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int64_t *out_y, uint32_t *out_m, uint32_t *out_d) {
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint64_t doe = (uint64_t)(z - era * 146097);
    uint64_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int64_t y = (int64_t)yoe + era * 400;
    uint64_t doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    uint64_t mp = (5u * doy + 2u) / 153u;
    uint32_t d = (uint32_t)(doy - (153u * mp + 2u) / 5u + 1u);
    uint32_t m = (uint32_t)(mp + (mp < 10u ? 3u : -9u));
    y += (m <= 2u) ? 1 : 0;
    *out_y = y;
    *out_m = m;
    *out_d = d;
}

static int64_t ymd_hms_to_epoch(uint32_t y, uint32_t mo, uint32_t d,
                                uint32_t hh, uint32_t mm, uint32_t ss) {
    int64_t days = days_from_civil((int64_t)y, mo, d);
    return days * 86400LL + (int64_t)hh * 3600LL + (int64_t)mm * 60LL + (int64_t)ss;
}

static void epoch_to_ymd_hms(int64_t epoch,
                             uint32_t *out_y, uint32_t *out_mo, uint32_t *out_d,
                             uint32_t *out_hh, uint32_t *out_mm, uint32_t *out_ss,
                             uint32_t *out_wday) {
    int64_t days = epoch / 86400LL;
    int64_t sod = epoch % 86400LL;
    if (sod < 0) {
        sod += 86400LL;
        days -= 1;
    }
    int64_t y = 1970;
    uint32_t mo = 1, d = 1;
    civil_from_days(days, &y, &mo, &d);
    if (y < 0) y = 0;

    int64_t wd = (days + 4) % 7; /* 1970-01-01 was Thursday (4) */
    if (wd < 0) wd += 7;

    if (out_y)  *out_y  = (uint32_t)y;
    if (out_mo) *out_mo = mo;
    if (out_d)  *out_d  = d;
    if (out_hh) *out_hh = (uint32_t)(sod / 3600LL);
    if (out_mm) *out_mm = (uint32_t)((sod % 3600LL) / 60LL);
    if (out_ss) *out_ss = (uint32_t)(sod % 60LL);
    if (out_wday) *out_wday = (uint32_t)wd;
}

void rtc_init(void) {
    uint8_t s1 = 0, m1 = 0, h1 = 0, d1 = 1, mo1 = 1, y1 = 26, c1 = 20;
    uint8_t s2 = 0, m2 = 0, h2 = 0, d2 = 1, mo2 = 1, y2 = 26, c2 = 20;
    uint8_t reg_b = 0x02u;

    /* Read twice until values match outside Update-In-Progress, with bounded timeout. */
    for (int tries = 0; tries < 64; tries++) {
        if (!cmos_wait_not_uip()) break;
        s1  = cmos_read(0x00u);
        m1  = cmos_read(0x02u);
        h1  = cmos_read(0x04u);
        d1  = cmos_read(0x07u);
        mo1 = cmos_read(0x08u);
        y1  = cmos_read(0x09u);
        c1  = cmos_read(0x32u);
        reg_b = cmos_read(0x0Bu);

        if (!cmos_wait_not_uip()) break;
        s2  = cmos_read(0x00u);
        m2  = cmos_read(0x02u);
        h2  = cmos_read(0x04u);
        d2  = cmos_read(0x07u);
        mo2 = cmos_read(0x08u);
        y2  = cmos_read(0x09u);
        c2  = cmos_read(0x32u);

        if (s1 == s2 && m1 == m2 && h1 == h2 &&
            d1 == d2 && mo1 == mo2 && y1 == y2 && c1 == c2) {
            break;
        }
    }

    int is_pm = (h1 & 0x80u) != 0;
    h1 &= 0x7Fu;

    if ((reg_b & 0x04u) == 0) {
        s1  = bcd_to_bin(s1);
        m1  = bcd_to_bin(m1);
        h1  = bcd_to_bin(h1);
        d1  = bcd_to_bin(d1);
        mo1 = bcd_to_bin(mo1);
        y1  = bcd_to_bin(y1);
        c1  = bcd_to_bin(c1);
    }
    if ((reg_b & 0x02u) == 0) {
        if (is_pm && h1 < 12u) {
            h1 = (uint8_t)(h1 + 12u);
        } else if (!is_pm && h1 == 12u) {
            h1 = 0u;
        }
    }

    uint32_t century = (c1 >= 19u && c1 <= 21u) ? (uint32_t)c1 : 20u;
    uint32_t year = century * 100u + (uint32_t)y1;
    if (year < 1970u || year > 2199u) year = 2026u;
    if (mo1 < 1u || mo1 > 12u) mo1 = 1u;
    uint32_t max_d = days_in_month((int64_t)year, mo1);
    if (d1 < 1u || d1 > max_d) d1 = 1u;
    if (h1 >= 24u) h1 = 0u;
    if (m1 >= 60u) m1 = 0u;
    if (s1 >= 60u) s1 = 0u;

    uint64_t irq = spin_lock_irqsave(&g_rtc_lock);
    g_base_hw_epoch  = ymd_hms_to_epoch(year, mo1, d1, h1, m1, s1);
    g_base_uptime_ms = pit_uptime_ms();
    g_tz_offset_min  = TIME_TZ_DEFAULT;
    g_rtc_local      = false;
    spin_unlock_irqrestore(&g_rtc_lock, irq);

    kprintf("[OK] RTC initialized: %04u-%02u-%02u %02u:%02u:%02u (default UTC-03:00, HW=UTC)\n",
            year, (unsigned)mo1, (unsigned)d1, (unsigned)h1, (unsigned)m1, (unsigned)s1);
}

static int32_t parse_signed_int(const char *s, int32_t fallback) {
    bool neg = false;
    if (*s == '-') {
        neg = true;
        s++;
    } else if (*s == '+') {
        s++;
    }
    if (*s < '0' || *s > '9') {
        return fallback;
    }
    int32_t val = 0;
    while (*s >= '0' && *s <= '9') {
        val = val * 10 + (int32_t)(*s - '0');
        s++;
    }
    return neg ? -val : val;
}

void rtc_load_config(void) {
    struct vfs_file *f = NULL;
    if (vfs_kernel_open("/disk/System/time.cfg", VFS_O_RDONLY, &f) != 0) {
        return;
    }
    char buf[160];
    int64_t n = vfs_kernel_read(f, buf, sizeof(buf) - 1);
    vfs_kernel_close(f);
    if (n <= 0) {
        return;
    }
    buf[n] = '\0';

    int32_t tz = g_tz_offset_min;
    bool local = g_rtc_local;

    char *p = buf;
    while (*p != '\0') {
        char *line = p;
        while (*p != '\0' && *p != '\n' && *p != '\r') p++;
        if (*p != '\0') {
            *p++ = '\0';
            while (*p == '\n' || *p == '\r') p++;
        }
        if (strncmp(line, "tz_offset_min=", 14) == 0) {
            int32_t v = parse_signed_int(line + 14, tz);
            if (v >= TIME_TZ_MIN_OFFSET && v <= TIME_TZ_MAX_OFFSET) {
                tz = v;
            }
        } else if (strncmp(line, "rtc_local=", 10) == 0) {
            int32_t v = parse_signed_int(line + 10, local ? 1 : 0);
            local = (v != 0);
        }
    }

    (void)rtc_set_config(tz, local);
    struct brunos_time_info ti;
    rtc_get_info(&ti);
    int32_t abs_tz = (ti.tz_offset_min < 0) ? -ti.tz_offset_min : ti.tz_offset_min;
    kprintf("[OK] Loaded time config: %04u-%02u-%02u %02u:%02u:%02u (UTC%c%02d:%02d, RTC=%s)\n",
            ti.year, ti.month, ti.day, ti.hour, ti.minute, ti.second,
            (ti.tz_offset_min < 0) ? '-' : '+',
            abs_tz / 60, abs_tz % 60,
            ti.rtc_local ? "LOCAL" : "UTC");
}

bool rtc_set_config(int32_t tz_offset_min, bool rtc_local) {
    if (tz_offset_min < TIME_TZ_MIN_OFFSET || tz_offset_min > TIME_TZ_MAX_OFFSET) {
        return false;
    }
    uint64_t irq = spin_lock_irqsave(&g_rtc_lock);
    g_tz_offset_min = tz_offset_min;
    g_rtc_local = rtc_local;
    spin_unlock_irqrestore(&g_rtc_lock, irq);
    return true;
}

int32_t rtc_tz_offset_min(void) {
    uint64_t irq = spin_lock_irqsave(&g_rtc_lock);
    int32_t v = g_tz_offset_min;
    spin_unlock_irqrestore(&g_rtc_lock, irq);
    return v;
}

bool rtc_is_local(void) {
    uint64_t irq = spin_lock_irqsave(&g_rtc_lock);
    bool v = g_rtc_local;
    spin_unlock_irqrestore(&g_rtc_lock, irq);
    return v;
}

void rtc_get_info(struct brunos_time_info *out) {
    if (out == NULL) return;
    uint64_t irq = spin_lock_irqsave(&g_rtc_lock);
    int64_t base_epoch = g_base_hw_epoch;
    uint64_t base_ms = g_base_uptime_ms;
    int32_t tz = g_tz_offset_min;
    bool local = g_rtc_local;
    spin_unlock_irqrestore(&g_rtc_lock, irq);

    int64_t elapsed = (int64_t)((pit_uptime_ms() - base_ms) / 1000ULL);
    int64_t hw_now = base_epoch + elapsed;
    int64_t local_now = local ? hw_now : (hw_now + (int64_t)tz * 60LL);

    epoch_to_ymd_hms(local_now,
                     &out->year, &out->month, &out->day,
                     &out->hour, &out->minute, &out->second,
                     &out->weekday);
    epoch_to_ymd_hms(hw_now,
                     &out->hw_year, &out->hw_month, &out->hw_day,
                     &out->hw_hour, &out->hw_minute, &out->hw_second,
                     NULL);
    out->tz_offset_min = tz;
    out->rtc_local = local ? 1u : 0u;
}

void rtc_get_time(uint32_t *hh, uint32_t *mm, uint32_t *ss) {
    struct brunos_time_info ti;
    rtc_get_info(&ti);
    if (hh) *hh = ti.hour;
    if (mm) *mm = ti.minute;
    if (ss) *ss = ti.second;
}
