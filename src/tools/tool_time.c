/*
 * time.tat - Read and set the CMOS real-time clock.
 * Usage: time | time -s HH:MM:SS | time -s YYYY-MM-DD HH:MM:SS
 *
 * The RTC lives behind ports 0x70/0x71, which Ring 3 cannot reach, so the
 * kernel performs the CMOS access through the rtc_read/rtc_write ABI calls.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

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

static void print_time(struct tat_api *api, const struct tat_rtc_time *t)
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

static int parse_time_arg(const char *s, struct tat_rtc_time *t)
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

static int parse_date_arg(const char *s, struct tat_rtc_time *t)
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
    struct tat_rtc_time now;

    if (!api->rtc_read || !api->rtc_write) {
        api->print("time: RTC API is unavailable\n");
        return 1;
    }
    if (argc == 1) {
        if (api->rtc_read(&now) != 0) {
            api->print("time: cannot read RTC\n");
            return 1;
        }
        print_time(api, &now);
        return 0;
    }
    if (t_streq(argv[1], "-s")) {
        if (argc == 3) {
            if (api->rtc_read(&now) != 0) {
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
        if (api->rtc_write(&now) != 0) {
            api->print("time: cannot write RTC\n");
            return 1;
        }
        if (api->rtc_read(&now) != 0) {
            api->print("time: set, but cannot read RTC back\n");
            return 1;
        }
        print_time(api, &now);
        return 0;
    }
    api->print("usage: time | time -s HH:MM:SS | time -s YYYY-MM-DD HH:MM:SS\n");
    return 1;
}
