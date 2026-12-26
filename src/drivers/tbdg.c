/*
 * tbdg.c - Tatra display driver (tbdg.to).
 *
 * Draws 2x-scaled 5x7 glyphs into the framebuffer described by to_api.
 * Geometry is re-read from the table on every call because the kernel can
 * switch modes at runtime through `res`.
 *
 * Author: PomWindowser, 2026
 */

#include "to_api.h"
#include "emergency_font.h"

#define CELL_W       12
#define CELL_H       16
#define FONT_SCALE   2
#define SHELL_BG     0x00000000u

static struct to_api *api;

static int tbdg_ready(void)
{
    unsigned long long minimum_pitch;

    if (!api || !api->fb || !api->width || !api->height)
        return 0;
    if (api->bpp != 24 && api->bpp != 32)
        return 0;
    minimum_pitch = (unsigned long long)api->width * (api->bpp / 8u);
    if (minimum_pitch > 0xFFFFFFFFull ||
        api->pitch < (unsigned int)minimum_pitch)
        return 0;
    return 1;
}

static void pixel(int x, int y, unsigned int color)
{
    unsigned char *p;
    unsigned int bytes;

    if (!tbdg_ready())
        return;
    if (x < 0 || y < 0 || (unsigned int)x >= api->width ||
        (unsigned int)y >= api->height)
        return;

    bytes = api->bpp / 8u;
    p = (unsigned char *)(api->fb + (unsigned int)y * api->pitch +
                          (unsigned int)x * bytes);
    p[0] = (unsigned char)color;
    p[1] = (unsigned char)(color >> 8);
    p[2] = (unsigned char)(color >> 16);
    if (bytes == 4)
        p[3] = (unsigned char)(color >> 24);
}

static void tbdg_fill(int x, int y, int w, int h, unsigned int color)
{
    int x0 = x;
    int y0 = y;
    int x1;
    int y1;
    unsigned int bytes;
    int yy;

    if (!tbdg_ready() || w <= 0 || h <= 0)
        return;
    if (x < 0) {
        if (w <= -x)
            return;
        w += x;
        x0 = 0;
    }
    if (y < 0) {
        if (h <= -y)
            return;
        h += y;
        y0 = 0;
    }
    if ((unsigned int)x0 >= api->width || (unsigned int)y0 >= api->height)
        return;
    if ((unsigned int)w > api->width - (unsigned int)x0)
        w = (int)(api->width - (unsigned int)x0);
    if ((unsigned int)h > api->height - (unsigned int)y0)
        h = (int)(api->height - (unsigned int)y0);
    if (w <= 0 || h <= 0)
        return;
    x1 = x0 + w;
    y1 = y0 + h;
    bytes = api->bpp / 8u;
    for (yy = y0; yy < y1; yy++) {
        unsigned char *row = (unsigned char *)(api->fb +
                              (unsigned int)yy * api->pitch +
                              (unsigned int)x0 * bytes);
        if (bytes == 4) {
            unsigned int *p32 = (unsigned int *)row;
            int count = x1 - x0;
            while (count-- > 0)
                *p32++ = color;
        } else {
            unsigned char *p = row;
            int count = x1 - x0;
            while (count-- > 0) {
                p[0] = (unsigned char)color;
                p[1] = (unsigned char)(color >> 8);
                p[2] = (unsigned char)(color >> 16);
                p += 3;
            }
        }
    }
}

static void tbdg_clear(unsigned int color)
{
    if (!tbdg_ready())
        return;
    tbdg_fill(0, 0, (int)api->width, (int)api->height, color);
}

static void tbdg_glyph(int x, int y, char c,
                       unsigned int fg, unsigned int bg)
{
    int col;
    int row;
    int sx;
    int sy;
    const unsigned char *glyph;

    if (!tbdg_ready())
        return;
    tbdg_fill(x, y, CELL_W, CELL_H, bg);
    if (c < 32 || c > 126)
        c = '?';
    glyph = emergency_glyphs[(int)c - 32];

    for (col = 0; col < 5; col++) {
        for (row = 0; row < 7; row++) {
            if (!(glyph[col] & (1u << row)))
                continue;
            for (sy = 0; sy < FONT_SCALE; sy++) {
                for (sx = 0; sx < FONT_SCALE; sx++) {
                    pixel(x + 1 + col * FONT_SCALE + sx,
                          y + 1 + row * FONT_SCALE + sy, fg);
                }
            }
        }
    }
}

static int tbdg_init(struct to_api *a)
{
    unsigned long long minimum_pitch;

    if (!a || a->abi != TO_API_ABI || a->size < sizeof(struct to_api))
        return -1;
    if (!a->fb || !a->width || !a->height)
        return -1;
    if (a->bpp != 24 && a->bpp != 32)
        return -1;

    minimum_pitch = (unsigned long long)a->width * (a->bpp / 8u);
    if (minimum_pitch > 0xFFFFFFFFull || a->pitch < (unsigned int)minimum_pitch)
        return -1;

    api = a;
    if (api->log)
        api->log("tbdg: emergency-font framebuffer renderer ready");
    return 0;
}

static void tbdg_tick(unsigned int ticks)
{
    (void)ticks;
}

static int tbdg_irq(unsigned int irq, void *frame)
{
    (void)irq;
    (void)frame;
    return 0;
}

static void tbdg_unload(void)
{
    if (api && api->log)
        api->log("tbdg: driver unloaded");
}

struct to_driver tbdg __attribute__((section(".drv_header"), used)) = {
    .magic      = TO_DRIVER_MAGIC,
    .abi        = TO_DRIVER_ABI,
    .name       = "tbdg",
    .init       = tbdg_init,
    .clear      = tbdg_clear,
    .fill_rect  = tbdg_fill,
    .draw_glyph = tbdg_glyph,
    .tick       = tbdg_tick,
    .irq        = tbdg_irq,
    .unload     = tbdg_unload,
};

void drv_entry(void) {}
