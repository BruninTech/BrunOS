#include "drivers/rtc.h"

#include "arch/io.h"
#include "drivers/pit.h"

#define CMOS_ADDR 0x70u
#define CMOS_DATA 0x71u

static uint32_t g_base_sec_of_day = 0;
static uint64_t g_base_uptime_ms  = 0;

static uint8_t cmos_read(uint8_t reg) {
    outb(CMOS_ADDR, reg);
    return inb(CMOS_DATA);
}

static int cmos_uip(void) {
    return (cmos_read(0x0Au) & 0x80u) != 0;
}

static uint8_t bcd_to_bin(uint8_t v) {
    return (uint8_t)((v & 0x0Fu) + ((v >> 4) * 10u));
}

void rtc_init(void) {
    uint8_t s1, m1, h1;
    uint8_t s2, m2, h2;
    uint8_t reg_b;

    /* Read twice until values match outside the Update-In-Progress window. */
    for (int tries = 0; tries < 64; tries++) {
        while (cmos_uip()) {
        }
        s1 = cmos_read(0x00u);
        m1 = cmos_read(0x02u);
        h1 = cmos_read(0x04u);
        reg_b = cmos_read(0x0Bu);

        while (cmos_uip()) {
        }
        s2 = cmos_read(0x00u);
        m2 = cmos_read(0x02u);
        h2 = cmos_read(0x04u);

        if (s1 == s2 && m1 == m2 && h1 == h2) {
            break;
        }
    }

    int is_pm = (h1 & 0x80u) != 0;
    h1 &= 0x7Fu;

    if ((reg_b & 0x04u) == 0) {
        s1 = bcd_to_bin(s1);
        m1 = bcd_to_bin(m1);
        h1 = bcd_to_bin(h1);
    }
    if ((reg_b & 0x02u) == 0) {
        if (is_pm && h1 < 12u) {
            h1 = (uint8_t)(h1 + 12u);
        } else if (!is_pm && h1 == 12u) {
            h1 = 0u;
        }
    }

    if (h1 >= 24u) h1 = 0u;
    if (m1 >= 60u) m1 = 0u;
    if (s1 >= 60u) s1 = 0u;

    g_base_sec_of_day = (uint32_t)h1 * 3600u + (uint32_t)m1 * 60u + (uint32_t)s1;
    g_base_uptime_ms  = pit_uptime_ms();
}

void rtc_get_time(uint32_t *hh, uint32_t *mm, uint32_t *ss) {
    uint64_t elapsed_sec = (pit_uptime_ms() - g_base_uptime_ms) / 1000ULL;
    uint32_t sec_of_day = (uint32_t)((g_base_sec_of_day + elapsed_sec) % 86400ULL);
    if (hh) *hh = sec_of_day / 3600u;
    if (mm) *mm = (sec_of_day % 3600u) / 60u;
    if (ss) *ss = sec_of_day % 60u;
}
