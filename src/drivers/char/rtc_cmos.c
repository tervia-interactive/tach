/*
 * drivers/char/rtc_cmos.c - CMOS real-time clock
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Reads the MC146818-compatible RTC through ports 0x70/0x71. The clock is
 * exposed as calendar fields (what FAT timestamps need) and as a Unix epoch.
 */
#include <drivers/char/rtc.h>
#include <hal/io.h>
#include <kernel/errno.h>
#include <kernel/types.h>

#define CMOS_ADDRESS 0x70
#define CMOS_DATA    0x71

#define CMOS_SECOND  0x00
#define CMOS_MINUTE  0x02
#define CMOS_HOUR    0x04
#define CMOS_DAY     0x07
#define CMOS_MONTH   0x08
#define CMOS_YEAR    0x09
#define CMOS_STATUS_A 0x0A
#define CMOS_STATUS_B 0x0B
#define CMOS_CENTURY 0x32

#define STATUS_A_UIP 0x80
#define STATUS_B_24H 0x02
#define STATUS_B_BINARY 0x04

static uint8_t cmos_read(uint8_t register_index) {
    hal_port_out(CMOS_ADDRESS, register_index);
    return hal_port_in(CMOS_DATA);
}

static bool cmos_available(void) {
#if defined(__i386__) || defined(__x86_64__)
    return true;
#else
    return false;
#endif
}

/* Waits for the update-in-progress flag and reads a self-consistent set of
 * fields (the RTC updates once per second; a read may straddle it). */
int rtc_cmos_read(struct rtc_time* out) {
    if (!out || !cmos_available()) return -ENODEV;
    uint8_t second, minute, hour, day, month, year, century;
    uint8_t last_second, last_minute, last_hour, last_day, last_month;
    uint8_t last_year;
    do {
        uint32_t spins = 1000000u;
        while ((cmos_read(CMOS_STATUS_A) & STATUS_A_UIP) && --spins) {}
        second = cmos_read(CMOS_SECOND);
        minute = cmos_read(CMOS_MINUTE);
        hour = cmos_read(CMOS_HOUR);
        day = cmos_read(CMOS_DAY);
        month = cmos_read(CMOS_MONTH);
        year = cmos_read(CMOS_YEAR);
        century = cmos_read(CMOS_CENTURY);
        last_second = cmos_read(CMOS_SECOND);
        last_minute = cmos_read(CMOS_MINUTE);
        last_hour = cmos_read(CMOS_HOUR);
        last_day = cmos_read(CMOS_DAY);
        last_month = cmos_read(CMOS_MONTH);
        last_year = cmos_read(CMOS_YEAR);
    } while (second != last_second || minute != last_minute ||
             hour != last_hour || day != last_day || month != last_month ||
             year != last_year);

    uint8_t status_b = cmos_read(CMOS_STATUS_B);
    bool binary = (status_b & STATUS_B_BINARY) != 0;
    if (!binary) {
        second = (uint8_t)((second & 0x0F) + 10 * (second >> 4));
        minute = (uint8_t)((minute & 0x0F) + 10 * (minute >> 4));
        hour = (uint8_t)((hour & 0x0F) + 10 * (hour >> 4));
        day = (uint8_t)((day & 0x0F) + 10 * (day >> 4));
        month = (uint8_t)((month & 0x0F) + 10 * (month >> 4));
        year = (uint8_t)((year & 0x0F) + 10 * (year >> 4));
        century = (uint8_t)((century & 0x0F) + 10 * (century >> 4));
    }
    bool pm = false;
    if (!(status_b & STATUS_B_24H)) {
        pm = (hour & 0x80) != 0;
        hour &= 0x7F;
        if (hour == 12) hour = 0;
        if (pm) hour = (uint8_t)(hour + 12);
    }
    if (century == 0 || century == 0xFF) century = year < 70 ? 20 : 19;

    out->year = (uint16_t)(century * 100 + year);
    out->month = month;
    out->day = day;
    out->hour = hour;
    out->minute = minute;
    out->second = second;
    return 0;
}

static int64_t days_from_civil(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    int era = (year >= 0 ? year : year - 399) / 400;
    unsigned yoe = (unsigned)(year - era * 400);
    unsigned doy = (153u * (month + (month > 2 ? -3 : 9)) + 2u) / 5u + day - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

uint64_t rtc_cmos_epoch(void) {
    struct rtc_time now;
    if (rtc_cmos_read(&now) < 0) return 0;
    int64_t days = days_from_civil(now.year, now.month, now.day);
    return (uint64_t)(days * 86400 + now.hour * 3600 + now.minute * 60 +
                      now.second);
}

/* FAT date/time (dir entry format) from the RTC. Used by fat32.c. */
void rtc_fat_time(uint16_t* fat_date, uint16_t* fat_time) {
    struct rtc_time now;
    if (rtc_cmos_read(&now) < 0) {
        now.year = 2026; now.month = 1; now.day = 1;
        now.hour = 0; now.minute = 0; now.second = 0;
    }
    if (now.year < 1980) now.year = 1980;
    if (now.year > 2107) now.year = 2107;
    if (fat_date)
        *fat_date = (uint16_t)(((now.year - 1980) << 9) |
                               ((now.month & 0x0F) << 5) | (now.day & 0x1F));
    if (fat_time)
        *fat_time = (uint16_t)(((now.hour & 0x1F) << 11) |
                               ((now.minute & 0x3F) << 5) |
                               ((now.second / 2) & 0x1F));
}

void rtc_cmos_init(void) {
    /* Nothing to program: the firmware leaves the RTC running. */
}
