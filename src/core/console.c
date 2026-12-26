/*
 * console.c - Serial output, framebuffer/VGA text console and kernel log.
 *
 * The console is available before the display driver is loaded. It uses the
 * emergency 5x7 font, scaled 2x into 12x16 cells, and can later route drawing
 * through the loaded display driver's con_ops implementation.
 *
 * Coordinates passed to con_ops are always pixel coordinates. The VGA text
 * fallback converts those coordinates to 80x25 character cells internally.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"
#include "emergency_font.h"

#define CELL_W       12
#define CELL_H       16
#define FONT_SCALE   2
#define LOG_PENDING  24
#define LOG_RING     24
#define LOG_DEFAULT_FG 0x00D8E0E8u
#define LOG_DEFAULT_BG 0x00000000u
#define VGA_COLS     80
#define VGA_ROWS     25

struct log_line {
    char prefix[16];
    char tag[8];
    char message[128];
    u32 tag_color;
};

static const u16 com1 = 0x3F8;
static u32 fb_addr;
static u32 fb_pitch;
static u32 fb_width;
static u32 fb_height;
static u32 fb_bpp;
static int video_kind; /* 0 = none, 1 = VGA text, 2 = framebuffer */
static int cols;
static int rows;
static int cx;
static int cy;
static u32 fg_color = 0x00D8E0E8u;
static u32 bg_color = 0x00000000u;
static const struct con_ops *active_ops;

static const char *color_mode = "normal";
static struct log_line pending[LOG_PENDING];
static int pending_count;
static struct log_line log_ring[LOG_RING];
static int log_ring_count;
static int log_ring_next;
static int video_ready;
static int log_video = 1;

/* ---------------------------------------------------------------- serial */

static void serial_wait_tx(void)
{
    u32 guard = 100000;
    while (guard-- && !(inb(com1 + 5) & 0x20u))
        ;
}

void serial_init(void)
{
    outb(com1 + 1, 0x00);
    outb(com1 + 3, 0x80);
    outb(com1 + 0, 0x01);
    outb(com1 + 1, 0x00);
    outb(com1 + 3, 0x03);
    outb(com1 + 2, 0xC7);
    outb(com1 + 4, 0x0B);
}

void serial_putc(char c)
{
    if (c == '\n') {
        serial_wait_tx();
        outb(com1, '\r');
    }
    serial_wait_tx();
    outb(com1, (u8)c);
}

void serial_puts(const char *s)
{
    if (!s)
        return;
    while (*s)
        serial_putc(*s++);
}

/* ------------------------------------------------------------ color modes */

static u32 color_luminance(u32 color)
{
    u32 r = (color >> 16) & 0xFFu;
    u32 g = (color >> 8) & 0xFFu;
    u32 b = color & 0xFFu;
    return (r * 30u + g * 59u + b * 11u) / 100u;
}

static const u32 vga_palette[16] = {
    0x00000000u, 0x000000AAu, 0x0000AA00u, 0x0000AAAAu,
    0x00AA0000u, 0x00AA00AAu, 0x00AA5500u, 0x00AAAAAAu,
    0x00555555u, 0x005555FFu, 0x0055FF55u, 0x0055FFFFu,
    0x00FF5555u, 0x00FF55FFu, 0x00FFFF55u, 0x00FFFFFFu
};

static u32 color_distance(u32 a, u32 b)
{
    i32 ar = (i32)((a >> 16) & 0xFFu) - (i32)((b >> 16) & 0xFFu);
    i32 ag = (i32)((a >> 8) & 0xFFu) - (i32)((b >> 8) & 0xFFu);
    i32 ab = (i32)(a & 0xFFu) - (i32)(b & 0xFFu);
    return (u32)(ar * ar + ag * ag + ab * ab);
}

static u32 nearest_vga_color(u32 color)
{
    u32 best = 0;
    u32 best_distance = 0xFFFFFFFFu;
    u32 i;

    for (i = 0; i < 16; i++) {
        u32 distance = color_distance(color, vga_palette[i]);
        if (distance < best_distance) {
            best_distance = distance;
            best = vga_palette[i];
        }
    }
    return best;
}

static u32 apply_color_mode(u32 color)
{
    u32 luma;
    u32 r;
    u32 g;
    u32 b;

    if (kstrcmp(color_mode, "normal") == 0)
        return color & 0x00FFFFFFu;
    if (kstrcmp(color_mode, "16") == 0)
        return nearest_vga_color(color);

    luma = color_luminance(color);
    if (kstrcmp(color_mode, "monochrome") == 0)
        return (luma << 16) | (luma << 8) | luma;
    if (kstrcmp(color_mode, "amber") == 0) {
        r = luma;
        g = (luma * 170u) / 255u;
        b = (luma * 32u) / 255u;
        return (r << 16) | (g << 8) | b;
    }
    if (kstrcmp(color_mode, "green") == 0) {
        r = (luma * 24u) / 255u;
        g = luma;
        b = (luma * 48u) / 255u;
        return (r << 16) | (g << 8) | b;
    }
    return color & 0x00FFFFFFu;
}

int console_set_color_mode(const char *mode)
{
    if (!mode)
        return -1;
    if (kstrcmp(mode, "normal") != 0 &&
        kstrcmp(mode, "monochrome") != 0 &&
        kstrcmp(mode, "amber") != 0 &&
        kstrcmp(mode, "green") != 0 &&
        kstrcmp(mode, "16") != 0)
        return -1;

    color_mode = mode;
    return 0;
}

const char *console_color_mode(void)
{
    return color_mode;
}

/* ----------------------------- drawing dispatch (all colors transformed) */

static void render_clear(u32 color)
{
    if (active_ops && active_ops->clear)
        active_ops->clear(apply_color_mode(color));
}

static void render_fill(int x, int y, int w, int h, u32 color)
{
    if (active_ops && active_ops->fill)
        active_ops->fill(x, y, w, h, apply_color_mode(color));
}

static void render_glyph(int x, int y, char c, u32 fg, u32 bg)
{
    if (active_ops && active_ops->glyph)
        active_ops->glyph(x, y, c, apply_color_mode(fg), apply_color_mode(bg));
}

/* ------------------------------------------------------------- framebuffer */

static void put_pixel(u32 x, u32 y, u32 color)
{
    u8 *p;

    if (x >= fb_width || y >= fb_height || !fb_addr)
        return;
    p = (u8 *)(fb_addr + y * fb_pitch + x * (fb_bpp / 8u));

    p[0] = (u8)color;
    p[1] = (u8)(color >> 8);
    p[2] = (u8)(color >> 16);
    if (fb_bpp == 32)
        p[3] = (u8)(color >> 24);
}

static void fb_fill(int x, int y, int w, int h, u32 color)
{
    int yy;
    int xx;

    if (w <= 0 || h <= 0)
        return;
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x >= (int)fb_width || y >= (int)fb_height)
        return;
    if (w > (int)fb_width - x)
        w = (int)fb_width - x;
    if (h > (int)fb_height - y)
        h = (int)fb_height - y;
    if (w <= 0 || h <= 0)
        return;

    for (yy = 0; yy < h; yy++)
        for (xx = 0; xx < w; xx++)
            put_pixel((u32)(x + xx), (u32)(y + yy), color);
}

static void fb_clear(u32 color)
{
    fb_fill(0, 0, (int)fb_width, (int)fb_height, color);
}

static void fb_glyph(int x, int y, char c, u32 fg, u32 bg)
{
    int row;
    int col;
    int sx;
    int sy;
    const u8 *glyph;

    fb_fill(x, y, CELL_W, CELL_H, bg);
    if (c < 32 || c > 126)
        c = '?';
    glyph = emergency_glyphs[(int)c - 32];

    for (col = 0; col < 5; col++) {
        for (row = 0; row < 7; row++) {
            if (!(glyph[col] & (1u << row)))
                continue;
            for (sy = 0; sy < FONT_SCALE; sy++)
                for (sx = 0; sx < FONT_SCALE; sx++)
                    put_pixel((u32)(x + 1 + col * FONT_SCALE + sx),
                              (u32)(y + 1 + row * FONT_SCALE + sy), fg);
        }
    }
}

/* --------------------------------------------------------------- VGA text */

static u8 vga_index(u32 color)
{
    u32 best = 0;
    u32 best_distance = 0xFFFFFFFFu;
    u32 i;

    for (i = 0; i < 16; i++) {
        u32 distance = color_distance(color, vga_palette[i]);
        if (distance < best_distance) {
            best_distance = distance;
            best = i;
        }
    }
    return (u8)best;
}

static void text_glyph(int x, int y, char c, u32 fg, u32 bg)
{
    int cell_x = x / CELL_W;
    int cell_y = y / CELL_H;
    u16 *cell;
    u8 attribute;

    if (cell_x < 0 || cell_x >= VGA_COLS || cell_y < 0 || cell_y >= VGA_ROWS)
        return;
    cell = (u16 *)(0xB8000u + (u32)(cell_y * VGA_COLS + cell_x) * 2u);
    attribute = (u8)(vga_index(fg) | (u8)(vga_index(bg) << 4));
    *cell = (u16)(u8)c | ((u16)attribute << 8);
}

static void text_fill(int x, int y, int w, int h, u32 color)
{
    int left;
    int top;
    int right;
    int bottom;
    int xx;
    int yy;

    if (w <= 0 || h <= 0)
        return;
    left = x < 0 ? 0 : x / CELL_W;
    top = y < 0 ? 0 : y / CELL_H;
    right = (x + w + CELL_W - 1) / CELL_W;
    bottom = (y + h + CELL_H - 1) / CELL_H;
    if (right > VGA_COLS)
        right = VGA_COLS;
    if (bottom > VGA_ROWS)
        bottom = VGA_ROWS;

    for (yy = top; yy < bottom; yy++)
        for (xx = left; xx < right; xx++)
            text_glyph(xx * CELL_W, yy * CELL_H, ' ', 0, color);
}

static void text_clear(u32 color)
{
    text_fill(0, 0, VGA_COLS * CELL_W, VGA_ROWS * CELL_H, color);
}

static const struct con_ops fallback_ops = {
    .clear = fb_clear,
    .fill = fb_fill,
    .glyph = fb_glyph,
};

static const struct con_ops text_ops = {
    .clear = text_clear,
    .fill = text_fill,
    .glyph = text_glyph,
};

/* ---------------------------------------------------------------- console */

void console_init(const struct boot_info *bi)
{
    if (bi && bi->framebuffer &&
        (bi->bpp == 24 || bi->bpp == 32) &&
        bi->width && bi->height &&
        (u64)bi->pitch >= (u64)bi->width * (bi->bpp / 8u)) {
        fb_addr = bi->framebuffer;
        fb_pitch = bi->pitch;
        fb_width = bi->width;
        fb_height = bi->height;
        fb_bpp = bi->bpp;
        cols = (int)(fb_width / CELL_W);
        rows = (int)(fb_height / CELL_H);
        if (cols < 1)
            cols = 1;
        if (rows < 1)
            rows = 1;
        active_ops = &fallback_ops;
        video_kind = 2;
    } else {
        cols = VGA_COLS;
        rows = VGA_ROWS;
        active_ops = &text_ops;
        video_kind = 1;
    }

    cx = 0;
    cy = 0;
    render_clear(bg_color);
}

int console_set_framebuffer(u32 addr, u32 pitch, u32 width, u32 height, u32 bpp)
{
    u64 bytes;

    if (!addr || !width || !height || (bpp != 24 && bpp != 32))
        return -1;
    if ((u64)pitch < (u64)width * (bpp / 8u))
        return -1;
    bytes = (u64)pitch * (u64)height;
    if (bytes > 0xFFFFFFFFull)
        return -1;

    fb_addr = addr;
    fb_pitch = pitch;
    fb_width = width;
    fb_height = height;
    fb_bpp = bpp;
    video_kind = 2;

    cols = (int)(fb_width / CELL_W);
    rows = (int)(fb_height / CELL_H);
    if (cols < 1)
        cols = 1;
    if (rows < 1)
        rows = 1;
    if (cx < 0)
        cx = 0;
    else if (cx >= cols)
        cx = cols - 1;
    if (cy < 0)
        cy = 0;
    else if (cy >= rows)
        cy = rows - 1;

    if (!active_ops || active_ops == &text_ops)
        active_ops = &fallback_ops;

    kmemset((void *)addr, 0, (usize)bytes);
    return 0;
}

void console_use_driver(const struct con_ops *ops)
{
    if (!ops || !ops->clear || !ops->fill || !ops->glyph)
        return;
    active_ops = ops;
    if (video_kind == 2) {
        cols = (int)(fb_width / CELL_W);
        rows = (int)(fb_height / CELL_H);
    }
}

void console_use_fallback(void)
{
    if (video_kind == 2)
        active_ops = &fallback_ops;
    else if (video_kind == 1)
        active_ops = &text_ops;
}

int console_has_framebuffer(void)
{
    return video_kind == 2;
}

void console_set_color(u32 fg, u32 bg)
{
    fg_color = fg;
    bg_color = bg;
}

static void scroll_up(void)
{
    if (video_kind == 2) {
        u32 row_bytes = fb_pitch * CELL_H;
        if (fb_height > CELL_H) {
            kmemmove((void *)fb_addr, (void *)(fb_addr + row_bytes),
                     fb_pitch * (fb_height - CELL_H));
        }
        render_fill(0, (int)(fb_height - CELL_H), (int)fb_width, CELL_H, bg_color);
    } else if (video_kind == 1) {
        kmemmove((void *)0xB8000u, (void *)(0xB8000u + VGA_COLS * 2u),
                 VGA_COLS * 2u * (VGA_ROWS - 1u));
        render_fill(0, (VGA_ROWS - 1) * CELL_H,
                    VGA_COLS * CELL_W, CELL_H, bg_color);
    }
}

void console_clear(void)
{
    if (!active_ops)
        return;
    render_clear(bg_color);
    cx = 0;
    cy = 0;
}

void console_fill(int x, int y, int w, int h, u32 color)
{
    render_fill(x, y, w, h, color);
}

void console_draw_glyph(int x, int y, char c, u32 fg, u32 bg)
{
    render_glyph(x, y, c, fg, bg);
}

void console_gotoxy(int x, int y)
{
    if (x >= 0 && x < cols)
        cx = x;
    if (y >= 0 && y < rows)
        cy = y;
}

int console_cursor_x(void) { return cx; }
int console_cursor_y(void) { return cy; }
int console_cols(void) { return cols; }
int console_rows(void) { return rows; }

void console_putc(char c)
{
    if (!active_ops)
        return;

    if (c == '\n') {
        cx = 0;
        cy++;
    } else if (c == '\r') {
        cx = 0;
    } else if (c == '\b') {
        if (cx > 0)
            cx--;
        render_glyph(cx * CELL_W, cy * CELL_H, ' ', fg_color, bg_color);
    } else if (c == '\t') {
        int target = (cx + 4) & ~3;
        while (cx < target && cx < cols)
            console_putc(' ');
        return;
    } else {
        render_glyph(cx * CELL_W, cy * CELL_H, c, fg_color, bg_color);
        cx++;
        if (cx >= cols) {
            cx = 0;
            cy++;
        }
    }

    if (cy >= rows) {
        scroll_up();
        cy = rows - 1;
    }
}

void console_puts(const char *s)
{
    if (!s)
        return;
    while (*s)
        console_putc(*s++);
}

void console_printf(const char *fmt, ...)
{
    char buffer[256];
    va_list ap;

    va_start(ap, fmt);
    kvsnprintf(buffer, sizeof(buffer), fmt, ap);
    va_end(ap);
    console_puts(buffer);
}

/* Line editor for the setup wizard and the login prompt. Enter returns the
 * length, Backspace removes the last character, Escape or a lost keyboard
 * aborts with -1. Secret input echoes one asterisk per character so the
 * password still shows that keys arrived. */
int console_read_line(char *out, u32 cap, int secret)
{
    u32 len = 0;

    if (!out || cap < 2)
        return -1;
    out[0] = '\0';
    for (;;) {
        int key = kbd_wait();
        if (key == KEY_ESC)
            return -1;
        if (key == KEY_ENTER || key == '\r') {
            out[len] = '\0';
            console_putc('\n');
            return (int)len;
        }
        if (key == KEY_BACK) {
            if (len) {
                len--;
                if (!secret)
                    console_puts("\b \b");
            }
            continue;
        }
        if (key < 0x20 || key > 0x7E)
            continue;
        if (len + 1u >= cap)
            continue;
        out[len++] = (char)key;
        if (!secret)
            console_putc((char)key);
    }
}

/* --------------------------------------------------------------------- log */

static u32 log_tag_color(const char *level, char *tag, u32 cap)
{
    if (level && kstrcmp(level, "OK") == 0) {
        kstrncpy(tag, " OK ", cap);
        return 0x0090FF90u;
    }
    if (level && kstrcmp(level, "WARN") == 0) {
        kstrncpy(tag, "WARN", cap);
        return 0x00FFE060u;
    }
    if (level && (kstrcmp(level, "ERR") == 0 || kstrcmp(level, "ERROR") == 0)) {
        kstrncpy(tag, " ERR ", cap);
        return 0x00FF8080u;
    }
    if (level && kstrcmp(level, "FAIL") == 0) {
        kstrncpy(tag, "FAIL", cap);
        return 0x00FF8080u;
    }
    kstrncpy(tag, "INFO", cap);
    return 0x0080FFFFu;
}

static void log_ring_add(const struct log_line *line)
{
    kmemcpy(&log_ring[log_ring_next], line, sizeof(*line));
    log_ring_next = (log_ring_next + 1) % LOG_RING;
    if (log_ring_count < LOG_RING)
        log_ring_count++;
}

static void log_print_line(const struct log_line *line)
{
    console_set_color(LOG_DEFAULT_FG, LOG_DEFAULT_BG);
    console_printf("%s ", line->prefix);
    console_set_color(line->tag_color, LOG_DEFAULT_BG);
    console_printf("[%s]", line->tag);
    console_set_color(LOG_DEFAULT_FG, LOG_DEFAULT_BG);
    console_printf(" %s\n", line->message);
}

void log_init(void)
{
    pending_count = 0;
    log_ring_count = 0;
    log_ring_next = 0;
    video_ready = 0;
    log_video = 1;
}

void log_set_video(int on)
{
    log_video = on ? 1 : 0;
}

void log_msg(const char *level, const char *fmt, ...)
{
    struct log_line item;
    char message[128];
    char text[200];
    u32 ticks = timer_ticks();
    va_list ap;

    if (!level)
        level = "INFO";
    va_start(ap, fmt);
    kvsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);

    kmemset(&item, 0, sizeof(item));
    item.tag_color = log_tag_color(level, item.tag, sizeof(item.tag));
    ksnprintf(item.prefix, sizeof(item.prefix), "[%04u.%03u]",
              ticks / 1000u, ticks % 1000u);
    kstrncpy(item.message, message, sizeof(item.message));

    ksnprintf(text, sizeof(text), "%s [%s] %s\n",
              item.prefix, item.tag, item.message);
    serial_puts(text);
    log_ring_add(&item);

    if (!log_video)
        return;
    if (video_ready) {
        log_print_line(&item);
    } else if (pending_count < LOG_PENDING) {
        kmemcpy(&pending[pending_count], &item, sizeof(item));
        pending_count++;
    }
}

void log_flush_pending(void)
{
    int i;
    video_ready = 1;
    for (i = 0; i < pending_count; i++)
        log_print_line(&pending[i]);
    pending_count = 0;
}

u32 log_recent_copy(char *out, u32 cap)
{
    u32 used = 0;
    u32 i;
    u32 start;

    if (!out || !cap)
        return 0;
    out[0] = '\0';
    start = log_ring_count < LOG_RING ? 0u : (u32)log_ring_next;
    for (i = 0; i < (u32)log_ring_count; i++) {
        const struct log_line *line = &log_ring[(start + i) % LOG_RING];
        int n;
        if (used + 1u >= cap)
            break;
        n = ksnprintf(out + used, cap - used, "%s [%s] %s\n",
                      line->prefix, line->tag, line->message);
        if (n < 0)
            break;
        if ((u32)n >= cap - used) {
            used = cap - 1u;
            break;
        }
        used += (u32)n;
    }
    out[used] = '\0';
    return used;
}
