/*
 * util.c - Freestanding string, formatting and checksum helpers.
 *
 * There is no libc in the image, so these are small. The formatter
 * only implements the handful of conversions used by logs, the shell and the
 * panic screen; adding richer printf behaviour here would grow the kernel for
 * no benefit.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"
#include <stdarg.h>

usize kstrlen(const char *s)
{
    usize n = 0;
    if (!s)
        return 0;
    while (s[n])
        n++;
    return n;
}

int kstrcmp(const char *a, const char *b)
{
    if (a == b)
        return 0;
    if (!a)
        return -1;
    if (!b)
        return 1;
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

int kstrncmp(const char *a, const char *b, usize n)
{
    if (a == b || !n)
        return 0;
    if (!a)
        return -1;
    if (!b)
        return 1;
    while (n && *a && *a == *b) {
        a++;
        b++;
        n--;
    }
    if (!n)
        return 0;
    return (unsigned char)*a - (unsigned char)*b;
}

char *kstrcpy(char *dst, const char *src)
{
    char *d = dst;
    if (!dst || !src)
        return dst;
    while ((*d++ = *src++))
        ;
    return dst;
}

char *kstrncpy(char *dst, const char *src, usize n)
{
    usize i = 0;
    if (!dst || !n)
        return dst;
    if (!src) {
        dst[0] = '\0';
        return dst;
    }
    for (; i + 1 < n && src[i]; i++)
        dst[i] = src[i];
    dst[i] = '\0';
    return dst;
}

void *kmemset(void *dst, int value, usize n)
{
    u8 *p = (u8 *)dst;
    if (!dst || !n)
        return dst;
    while (n--)
        *p++ = (u8)value;
    return dst;
}

void *kmemcpy(void *dst, const void *src, usize n)
{
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    if (!dst || !src || !n)
        return dst;
    while (n--)
        *d++ = *s++;
    return dst;
}

void *kmemmove(void *dst, const void *src, usize n)
{
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    if (!dst || !src || d == s || n == 0)
        return dst;
    if (d < s) {
        while (n--)
            *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--)
            *--d = *--s;
    }
    return dst;
}

static void append_number(char *out, usize cap, usize *pos, u32 value, u32 base,
                          int upper, int negative, int width, int zero, int left)
{
    char tmp[32];
    int n = 0;
    int digits;
    char fill = ' ';

    if (negative) {
        if (*pos + 1 < cap)
            out[(*pos)++] = '-';
        if (width > 0)
            width--;
    }
    do {
        u32 digit = value % base;
        tmp[n++] = (char)(digit < 10 ? '0' + digit : (upper ? 'A' : 'a') + digit - 10);
        value /= base;
    } while (value);
    digits = n;

    if (zero)
        fill = '0';
    if (!left) {
        while (width > digits) {
            if (*pos + 1 < cap)
                out[(*pos)++] = fill;
            width--;
        }
    }
    while (n--)
        if (*pos + 1 < cap)
            out[(*pos)++] = tmp[n];
    if (left) {
        while (width > digits) {
            if (*pos + 1 < cap)
                out[(*pos)++] = ' ';
            width--;
        }
    }
}

int ksnprintf(char *out, usize cap, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (!fmt)
        return 0;
    va_start(ap, fmt);
    n = kvsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n;
}

int kvsnprintf(char *out, usize cap, const char *fmt, va_list ap)
{
    usize pos = 0;

    if (!out || !cap)
        return 0;
    if (!fmt) {
        out[0] = '\0';
        return 0;
    }
    while (*fmt) {
        if (*fmt != '%') {
            if (pos + 1 < cap)
                out[pos++] = *fmt;
            fmt++;
            continue;
        }
        fmt++;
        int zero = 0;
        int left = 0;
        int width = 0;
        if (*fmt == '-') {
            left = 1;
            fmt++;
        }
        if (*fmt == '0') {
            zero = 1;
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            if (width < 64)
                width = width * 10 + (*fmt - '0');
            fmt++;
        }
        if (width > 64)
            width = 64;
        switch (*fmt) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            int pad = width - (int)kstrlen(s);
            if (!left) {
                while (pad-- > 0) {
                    if (pos + 1 < cap)
                        out[pos++] = ' ';
                }
            }
            while (*s && pos + 1 < cap)
                out[pos++] = *s++;
            if (left) {
                while (pad-- > 0) {
                    if (pos + 1 < cap)
                        out[pos++] = ' ';
                }
            }
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            if (pos + 1 < cap)
                out[pos++] = c;
            break;
        }
        case 'd': {
            i32 v = va_arg(ap, i32);
            u32 mag = (u32)(v < 0 ? -(i64)v : v);
            append_number(out, cap, &pos, mag, 10, 0, v < 0, width, zero, left);
            break;
        }
        case 'u':
            append_number(out, cap, &pos, va_arg(ap, u32), 10, 0, 0, width, zero, left);
            break;
        case 'x':
            append_number(out, cap, &pos, va_arg(ap, u32), 16, 0, 0, width, zero, left);
            break;
        case 'X':
            append_number(out, cap, &pos, va_arg(ap, u32), 16, 1, 0, width, zero, left);
            break;
        case 'p':
            if (pos + 2 < cap) {
                out[pos++] = '0';
                out[pos++] = 'x';
            }
            append_number(out, cap, &pos, va_arg(ap, u32), 16, 0, 0, 8, 1, 0);
            break;
        case '%':
            if (pos + 1 < cap)
                out[pos++] = '%';
            break;
        default:
            if (pos + 1 < cap)
                out[pos++] = '%';
            if (*fmt && pos + 1 < cap)
                out[pos++] = *fmt;
            break;
        }
        if (*fmt)
            fmt++;
    }
    if (pos < cap)
        out[pos] = '\0';
    else
        out[cap - 1] = '\0';
    return (int)pos;
}

u32 kcrc32(const void *data, usize size)
{
    const u8 *p = (const u8 *)data;
    u32 crc = 0xFFFFFFFFu;
    usize i;
    int bit;

    if (!data)
        return 0;
    for (i = 0; i < size; i++) {
        crc ^= p[i];
        for (bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xFFFFFFFFu;
}

u32 kstrtoul(const char *s)
{
    u32 v = 0;
    if (!s)
        return 0;
    while (*s >= '0' && *s <= '9') {
        u32 digit = (u32)(*s - '0');
        if (v > (0xFFFFFFFFu - digit) / 10u)
            return 0xFFFFFFFFu;
        v = v * 10u + digit;
        s++;
    }
    return v;
}

void kstrlower(char *s)
{
    if (!s)
        return;
    while (*s) {
        if (*s >= 'A' && *s <= 'Z')
            *s = (char)(*s - 'A' + 'a');
        s++;
    }
}
