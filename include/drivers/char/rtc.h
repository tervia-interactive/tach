/* tach - CMOS real-time clock */
#ifndef _DRIVERS_CHAR_RTC_H
#define _DRIVERS_CHAR_RTC_H

#include <kernel/types.h>

struct rtc_time {
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
};

void rtc_cmos_init(void);
/* 0 on success, -ENODEV on platforms without a CMOS RTC. */
int rtc_cmos_read(struct rtc_time* out);
/* Unix epoch (seconds), or 0 when the RTC is unavailable. */
uint64_t rtc_cmos_epoch(void);
/* FAT directory-entry date/time; falls back to 2026-01-01 when unavailable. */
void rtc_fat_time(uint16_t* fat_date, uint16_t* fat_time);

#endif /* _DRIVERS_CHAR_RTC_H */
