/*
 * time.tat - Read and set the CMOS real-time clock.
 * Usage: time | time -s HH:MM:SS | time -s YYYY-MM-DD HH:MM:SS
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

struct rtc_time {
    unsigned int year;
    unsigned int month;
    unsigned int day;
    unsigned int hour;
    unsigned int minute;
    unsigned int second;
};

static inline unsigned char io_inb(unsigned short port)
{
    unsigned char value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void io_outb(unsigned short port, unsigned char value)
{
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

static unsigned char cmos_read(unsigned char reg)
{
    io_outb(0x70, reg);
    return io_inb(0x71);
}

static void cmos_write(unsigned char reg, unsigned char value)
{
    io_outb(0x70, reg);
    io_outb(0x71, value);
}

static int cmos_wait_uip(void)
{
    unsigned int guard = 1000000u;

    while ((cmos_read(0x0A) & 0x80u) != 0) {
        if (--guard == 0)
            return -1;
    }
    return 0;
}

static int bcd_valid(unsigned char value)
{
    return (value & 0x0Fu) <= 9u && ((value >> 4) & 0x0Fu) <= 9u;
}

static unsigned int bcd_to_bin(unsigned char value)
{
    return (unsigned int)((value >> 4) * 10u + (value & 0x0Fu));
}

static unsigned char bin_to_bcd(unsigned int value)
{
    return (unsigned char)(((value / 10u) << 4) | (value % 10u));
}

static int rtc_read(struct rtc_time *out)
{
    unsigned char status_b;
    unsigned char sec, min, day, month, year, century;
    unsigned char raw_hour;
    unsigned int h, pm;
    unsigned int cent;

    if (!out || cmos_wait_uip() != 0)
        return -1;
    status_b = cmos_read(0x0B);

    sec = cmos_read(0x00);
    min = cmos_read(0x02);
    raw_hour = cmos_read(0x04);
    day = cmos_read(0x07);
    month = cmos_read(0x08);
    year = cmos_read(0x09);
    century = cmos_read(0x32);

    for (;;) {
        unsigned char check;
        if (cmos_wait_uip() != 0)
            return -1;
        check = cmos_read(0x00);
        if (check == sec)
            break;
        sec = check;
        min = cmos_read(0x02);
        raw_hour = cmos_read(0x04);
        day = cmos_read(0x07);
        month = cmos_read(0x08);
        year = cmos_read(0x09);
        century = cmos_read(0x32);
    }

    if ((status_b & 0x04u) == 0) {
        unsigned char hour_low = raw_hour & 0x7Fu;
        if (!bcd_valid(sec) || !bcd_valid(min) || !bcd_valid(hour_low) ||
            !bcd_valid(day) || !bcd_valid(month) || !bcd_valid(year))
            return -1;
        out->second = bcd_to_bin(sec);
        out->minute = bcd_to_bin(min);
        out->day = bcd_to_bin(day);
        out->month = bcd_to_bin(month);
        h = bcd_to_bin(hour_low);
        if (century && bcd_valid(century))
            cent = bcd_to_bin(century);
        else
            cent = 0;
        out->year = bcd_to_bin(year);
    } else {
        out->second = sec;
        out->minute = min;
        out->day = day;
        out->month = month;
        h = raw_hour & 0x7Fu;
        cent = century;
        out->year = year;
    }

    if ((status_b & 0x02u) == 0) {
        pm = (raw_hour & 0x80u) != 0;
        if (h == 12u)
            h = 0u;
        if (pm)
            h += 12u;
    }
    if (h > 23u || out->minute > 59u || out->second > 59u)
        return -1;
    if (out->month < 1u || out->month > 12u || out->day < 1u || out->day > 31u)
        return -1;
    if (out->year > 99u)
        return -1;
    if (cent < 19u || cent > 99u)
        cent = 20u;
    out->hour = h;
    out->year += cent * 100u;
    return 0;
}

static int rtc_write(const struct rtc_time *in)
{
    unsigned char status_b;
    unsigned char sec, min, hour, day, month, year, century;
    int bcd;

    if (!in || cmos_wait_uip() != 0)
        return -1;
    if (in->year < 1970u || in->year > 9999u || in->month < 1u ||
        in->month > 12u || in->day < 1u || in->day > 31u ||
        in->hour > 23u || in->minute > 59u || in->second > 59u)
        return -1;

    status_b = cmos_read(0x0B);
    bcd = (status_b & 0x04u) == 0;
    century = (unsigned char)(in->year / 100u);
    year = (unsigned char)(in->year % 100u);
    if (bcd) {
        sec = bin_to_bcd(in->second);
        min = bin_to_bcd(in->minute);
        hour = bin_to_bcd(in->hour);
        day = bin_to_bcd(in->day);
        month = bin_to_bcd(in->month);
        year = bin_to_bcd(year);
        century = bin_to_bcd(century);
    } else {
        sec = (unsigned char)in->second;
        min = (unsigned char)in->minute;
        hour = (unsigned char)in->hour;
        day = (unsigned char)in->day;
        month = (unsigned char)in->month;
    }

    /* Stop updates and keep the clock in 24-hour mode while encoding. */
    cmos_write(0x0B, (unsigned char)(status_b | 0x80u | 0x02u));
    cmos_write(0x00, sec);
    cmos_write(0x02, min);
    cmos_write(0x04, hour);
    cmos_write(0x07, day);
    cmos_write(0x08, month);
    cmos_write(0x09, year);
    cmos_write(0x32, century);
    cmos_write(0x0B, (unsigned char)((status_b | 0x02u) & 0x7Fu));
    return 0;
}

static void print_2(struct tat_api *api, unsigned int value)
{
    api->putchar((char)('0' + (value / 10u) % 10u));
    api->putchar((char)('0' + value % 10u));
}

static void print_4(struct tat_api *api, unsigned int value)
{
    api->putchar((char)('0' + (value / 1000u) % 10u));
    api->putchar((char)('0' + (value / 100u) % 10u));
    api->putchar((char)('0' + (value / 10u) % 10u));
    api->putchar((char)('0' + value % 10u));
}

static void print_time(struct tat_api *api, const struct rtc_time *t)
{
    print_4(api, t->year);
    api->putchar('-');
    print_2(api, t->month);
    api->putchar('-');
    print_2(api, t->day);
    api->putchar(' ');
    print_2(api, t->hour);
    api->putchar(':');
    print_2(api, t->minute);
    api->putchar(':');
    print_2(api, t->second);
    api->putchar('\n');
}

static int is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int parse_time_arg(const char *s, struct rtc_time *t)
{
    unsigned int h, m, sec;

    if (!is_digit(s[0]) || !is_digit(s[1]) || s[2] != ':' ||
        !is_digit(s[3]) || !is_digit(s[4]) || s[5] != ':' ||
        !is_digit(s[6]) || !is_digit(s[7]) || s[8] != '\0')
        return -1;
    h = (unsigned int)(s[0] - '0') * 10u + (unsigned int)(s[1] - '0');
    m = (unsigned int)(s[3] - '0') * 10u + (unsigned int)(s[4] - '0');
    sec = (unsigned int)(s[6] - '0') * 10u + (unsigned int)(s[7] - '0');
    if (h > 23u || m > 59u || sec > 59u)
        return -1;
    t->hour = h;
    t->minute = m;
    t->second = sec;
    return 0;
}

static int parse_date_arg(const char *s, struct rtc_time *t)
{
    static const unsigned char month_days[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    unsigned int year, month, day, max_day;
    int leap;

    if (!is_digit(s[0]) || !is_digit(s[1]) || !is_digit(s[2]) ||
        !is_digit(s[3]) || s[4] != '-' || !is_digit(s[5]) ||
        !is_digit(s[6]) || s[7] != '-' || !is_digit(s[8]) ||
        !is_digit(s[9]) || s[10] != '\0')
        return -1;
    year = (unsigned int)(s[0] - '0') * 1000u +
           (unsigned int)(s[1] - '0') * 100u +
           (unsigned int)(s[2] - '0') * 10u + (unsigned int)(s[3] - '0');
    month = (unsigned int)(s[5] - '0') * 10u + (unsigned int)(s[6] - '0');
    day = (unsigned int)(s[8] - '0') * 10u + (unsigned int)(s[9] - '0');
    if (year < 1970u || year > 9999u || month < 1u || month > 12u)
        return -1;
    max_day = month_days[month - 1u];
    leap = (year % 400u == 0u) || (year % 4u == 0u && year % 100u != 0u);
    if (month == 2u && leap)
        max_day = 29u;
    if (day < 1u || day > max_day)
        return -1;
    t->year = year;
    t->month = month;
    t->day = day;
    return 0;
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    struct rtc_time now;

    if (argc == 1) {
        if (rtc_read(&now) != 0) {
            api->print("time: cannot read RTC\n");
            return 1;
        }
        print_time(api, &now);
        return 0;
    }
    if (t_streq(argv[1], "-s")) {
        if (argc == 3) {
            if (rtc_read(&now) != 0) {
                api->print("time: cannot read RTC\n");
                return 1;
            }
            if (parse_time_arg(argv[2], &now) != 0) {
                api->print("time: invalid time (use HH:MM:SS, 00:00:00-23:59:59)\n");
                return 1;
            }
        } else if (argc == 4) {
            if (parse_date_arg(argv[2], &now) != 0) {
                api->print("time: invalid date (use YYYY-MM-DD)\n");
                return 1;
            }
            if (parse_time_arg(argv[3], &now) != 0) {
                api->print("time: invalid time (use HH:MM:SS, 00:00:00-23:59:59)\n");
                return 1;
            }
        } else {
            api->print("usage: time | time -s HH:MM:SS | time -s YYYY-MM-DD HH:MM:SS\n");
            return 1;
        }
        if (rtc_write(&now) != 0) {
            api->print("time: cannot write RTC\n");
            return 1;
        }
        if (rtc_read(&now) != 0) {
            api->print("time: set, but cannot read RTC back\n");
            return 1;
        }
        print_time(api, &now);
        return 0;
    }
    api->print("usage: time | time -s HH:MM:SS | time -s YYYY-MM-DD HH:MM:SS\n");
    return 1;
}
