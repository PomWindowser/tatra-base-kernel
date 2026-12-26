/*
 * displaytest.tat - Visual display check for the active framebuffer mode.
 *
 * Stages: RGB bars/gradients, geometry + fill benchmark, a fixed-point
 * rotating cube and pyramid wireframe, then a C:/Fonts glyph check.
 * Any key advances, Esc aborts, and the screen is cleared to black before
 * returning to the shell.
 *
 * Author: PomWindowser, 2026
 */
#include "tools_common.h"

#define KEY_ESC 0x1Bu

static const int sin_q8[64] = {
      0,   25,   50,   74,   98,  121,  142,  162,
    181,  198,  213,  226,  237,  245,  251,  255,
    256,  255,  251,  245,  237,  226,  213,  198,
    181,  162,  142,  121,   98,   74,   50,   25,
      0,  -25,  -50,  -74,  -98, -121, -142, -162,
   -181, -198, -213, -226, -237, -245, -251, -255,
   -256, -255, -251, -245, -237, -226, -213, -198,
   -181, -162, -142, -121,  -98,  -74,  -50,  -25
};

static int poll_advance(struct tat_api *api, int *esc)
{
    unsigned int key;

    if (!api->read_key)
        return 0;
    key = api->read_key();
    if (!key)
        return 0;
    if (key == KEY_ESC)
        *esc = 1;
    return 1;
}

static int wait_stage(struct tat_api *api, int *esc)
{
    if (!api->read_key)
        return 0;
    for (;;) {
        if (poll_advance(api, esc))
            return *esc ? 1 : 0;
    }
}

static void outline_rect(struct tat_api *api, int x, int y, int w, int h,
                         unsigned int color)
{
    if (w <= 0 || h <= 0)
        return;
    api->fill_rect((unsigned int)x, (unsigned int)y, (unsigned int)w, 1, color);
    api->fill_rect((unsigned int)x, (unsigned int)(y + h - 1),
                   (unsigned int)w, 1, color);
    api->fill_rect((unsigned int)x, (unsigned int)y, 1,
                   (unsigned int)h, color);
    api->fill_rect((unsigned int)(x + w - 1), (unsigned int)y, 1,
                   (unsigned int)h, color);
}

static void stage_rgb(struct tat_api *api, unsigned int w, unsigned int h)
{
    unsigned int seg = w / 3u;
    unsigned int bar_h = h / 4u;
    unsigned int x;
    unsigned int y;
    unsigned int y0;
    unsigned int span;

    if (!seg)
        seg = 1;
    if (!bar_h)
        bar_h = h;

    for (x = 0; x < w; x++) {
        unsigned int phase = x / seg;
        unsigned int local;
        unsigned int range = seg > 1u ? seg - 1u : 1u;
        unsigned int intensity;
        unsigned int color;

        if (phase > 2u)
            phase = 2u;
        local = x - phase * seg;
        intensity = (local * 255u) / range;
        if (intensity > 255u)
            intensity = 255u;
        if (phase == 0u)
            color = intensity << 16;
        else if (phase == 1u)
            color = intensity << 8;
        else
            color = intensity;
        if (bar_h && x < w)
            api->fill_rect(x, 0, 1, bar_h, color);
    }

    y0 = h / 2u;
    span = h > y0 ? h - y0 : 1u;
    for (y = y0; y < h; y++) {
        unsigned int intensity = ((y - y0) * 255u) / span;
        unsigned int color;
        if (intensity > 255u)
            intensity = 255u;
        color = (intensity << 16) | (intensity << 8) | intensity;
        if (y < h)
            api->fill_rect(0, y, w, 1, color);
    }
}

/* Returns 1 when a key was consumed during the benchmark. */
static int stage_bench(struct tat_api *api, unsigned int w, unsigned int h,
                       int *esc)
{
    unsigned int start = api->ticks ? api->ticks() : 0u;
    unsigned int elapsed;
    unsigned int i;
    unsigned int min_dim = w < h ? w : h;
    unsigned int step;

    for (i = 0; i < 4u; i++) {
        unsigned int color = (i & 1u) ? 0x00000000u : 0x00FFFFFFu;
        api->fill_rect(0, 0, w, h, color);
        if (poll_advance(api, esc))
            return 1;
    }
    elapsed = api->ticks ? api->ticks() - start : 0u;

    step = min_dim / 18u;
    for (i = 1u; i <= 8u && step > 0u; i++) {
        unsigned int margin = i * step;
        unsigned int rw;
        unsigned int rh;
        if (margin * 2u >= min_dim)
            break;
        rw = w > margin * 2u ? w - margin * 2u : 0u;
        rh = h > margin * 2u ? h - margin * 2u : 0u;
        if (!rw || !rh)
            break;
        outline_rect(api, (int)margin, (int)margin, (int)rw, (int)rh,
                     (i & 1u) ? 0x0000C0FFu : 0x00FFC040u);
    }

    api->print("[2/4] geometry/fill benchmark: 4 full frames in ");
    t_print_u32(api, elapsed);
    api->print(" ticks\n");
    return 0;
}

static void project_point(int x, int y, int z, int angle,
                          int cx, int cy, int focal,
                          int *out_x, int *out_y)
{
    int s = sin_q8[angle & 63];
    int c = sin_q8[(angle + 16) & 63];
    int rx;
    int ry;
    int rz;
    int denom;

    ry = y;
    rx = (x * c - z * s) / 256;
    rz = (x * s + z * c) / 256;
    denom = rz + 600;
    if (denom < 96)
        denom = 96;
    *out_x = cx + (rx * focal) / denom;
    *out_y = cy - (ry * focal) / denom;
}

static void clamped_line(struct tat_api *api, int x0, int y0, int x1, int y1,
                         int min_x, int min_y, int max_x, int max_y,
                         unsigned int color)
{
    int dx;
    int dy;
    int sx;
    int sy;
    int err;

    if (x0 < min_x) x0 = min_x;
    if (x0 > max_x) x0 = max_x;
    if (y0 < min_y) y0 = min_y;
    if (y0 > max_y) y0 = max_y;
    if (x1 < min_x) x1 = min_x;
    if (x1 > max_x) x1 = max_x;
    if (y1 < min_y) y1 = min_y;
    if (y1 > max_y) y1 = max_y;

    dx = x1 > x0 ? x1 - x0 : x0 - x1;
    sx = x0 < x1 ? 1 : -1;
    dy = y1 > y0 ? y0 - y1 : y1 - y0;
    sy = y0 < y1 ? 1 : -1;
    err = dx + dy;

    for (;;) {
        if (x0 >= min_x && x0 <= max_x && y0 >= min_y && y0 <= max_y)
            api->set_pixel((unsigned int)x0, (unsigned int)y0, color);
        if (x0 == x1 && y0 == y1)
            break;
        {
            int e2 = err * 2;
            if (e2 >= dy) {
                err += dy;
                x0 += sx;
            }
            if (e2 <= dx) {
                err += dx;
                y0 += sy;
            }
        }
    }
}

static void draw_shape(struct tat_api *api, const int *vx, const int *vy,
                       const int *vz, const unsigned char (*edges)[2],
                       unsigned int edge_count, int angle, int cx, int cy,
                       int focal, int min_x, int min_y, int max_x, int max_y,
                       unsigned int color)
{
    int px[8];
    int py[8];
    unsigned int i;

    for (i = 0; i < 8u; i++)
        project_point(vx[i], vy[i], vz[i], angle, cx, cy, focal,
                      &px[i], &py[i]);
    for (i = 0; i < edge_count; i++) {
        unsigned int a = edges[i][0];
        unsigned int b = edges[i][1];
        clamped_line(api, px[a], py[a], px[b], py[b],
                     min_x, min_y, max_x, max_y, color);
    }
}

/* Returns 1 when a key was consumed. */
static int stage_wireframe(struct tat_api *api, unsigned int w, unsigned int h,
                           int *esc)
{
    static const int cube_x[8] = { -110, 110, 110, -110, -110, 110, 110, -110 };
    static const int cube_y[8] = { -110, -110, 110, 110, -110, -110, 110, 110 };
    static const int cube_z[8] = { -110, -110, -110, -110, 110, 110, 110, 110 };
    static const unsigned char cube_e[12][2] = {
        {0,1},{1,2},{2,3},{3,0}, {4,5},{5,6},{6,7},{7,4},
        {0,4},{1,5},{2,6},{3,7}
    };
    static const int pyr_x[8] = { -95, 95, 95, -95, 0, 0, 0, 0 };
    static const int pyr_y[8] = { 90, 90, 90, 90, -130, 0, 0, 0 };
    static const int pyr_z[8] = { -95, -95, 95, 95, 0, 0, 0, 0 };
    static const unsigned char pyr_e[8][2] = {
        {0,1},{1,2},{2,3},{3,0}, {0,4},{1,4},{2,4},{3,4}
    };
    unsigned int min_dim = w < h ? w : h;
    unsigned int side;
    int vx;
    int vy;
    int focal;
    int angle = 0;
    int cx_cube;
    int cx_pyr;
    int cy;
    unsigned int last = api->ticks ? api->ticks() : 0u;

    if (min_dim < 32u)
        return 0;
    side = (min_dim * 3u) / 4u;
    if (side < 32u)
        side = min_dim;
    vx = (int)((w - side) / 2u);
    vy = (int)((h - side) / 2u);
    focal = (int)((side * 3u) / 5u);
    cx_cube = vx + (int)(side / 3u);
    cx_pyr = vx + (int)((side * 2u) / 3u);
    cy = vy + (int)(side / 2u);

    api->print("[3/4] fixed-point 3D cube + pyramid... ");
    for (;;) {
        api->fill_rect((unsigned int)vx, (unsigned int)vy, side, side, 0u);
        draw_shape(api, cube_x, cube_y, cube_z, cube_e, 12u, angle,
                   cx_cube, cy, focal, vx, vy, vx + (int)side - 1,
                   vy + (int)side - 1, 0x0040E0FFu);
        draw_shape(api, pyr_x, pyr_y, pyr_z, pyr_e, 8u, angle,
                   cx_pyr, cy, focal, vx, vy, vx + (int)side - 1,
                   vy + (int)side - 1, 0x00FFB040u);
        if (!api->read_key)
            return 0;
        if (poll_advance(api, esc))
            return 1;
        angle = (angle + 3) & 63;
        if (api->ticks) {
            while ((api->ticks() - last) < 33u) {
                if (poll_advance(api, esc))
                    return 1;
            }
            last = api->ticks();
        }
    }
}

static void stage_glyphs(struct tat_api *api, unsigned int w, unsigned int h)
{
    unsigned int y0 = h > 16u ? 16u : 0u;
    unsigned int cols = w / 12u;
    unsigned int rows = (h > y0) ? (h - y0) / 16u : 0u;
    int font_dir = api->exists ? api->exists("C:/Fonts") : -1;
    unsigned int i;

    if (api->clear)
        api->clear();
    else
        api->fill_rect(0, 0, w, h, 0x00000000u);

    api->print("[4/4] glyphs (C:/Fonts: ");
    if (font_dir == 1)
        api->print("present");
    else if (font_dir == -1)
        api->print("not checked");
    else
        api->print("missing, kernel font used");
    api->print(")\n");

    if (!cols || !rows)
        return;
    if (cols > 16u)
        cols = 16u;
    if (rows > 8u)
        rows = 8u;
    for (i = 0; i < 95u; i++) {
        unsigned int col = i % cols;
        unsigned int row = i / cols;
        unsigned int x = col * 12u;
        unsigned int y = y0 + row * 16u;
        if (row >= rows)
            break;
        if (x + 12u > w || y + 16u > h)
            continue;
        api->draw_glyph(x, y, (char)(32u + i), 0x00FFFFFFu, 0x00000000u);
    }
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    unsigned int w = 0, h = 0, bpp = 0, pitch = 0;
    int esc = 0;

    (void)argc;
    (void)argv;
    if (!api->get_screen_info || !api->fill_rect ||
        !api->set_pixel || !api->draw_glyph) {
        api->print("error: kernel is missing graphics API calls\n");
        return 1;
    }
    if (api->get_screen_info(&w, &h, &bpp, &pitch) != 0 ||
        w == 0 || h == 0) {
        api->print("error: display not initialized\n");
        return 1;
    }
    (void)bpp;
    (void)pitch;

    api->print("displaytest: press any key to advance, Esc to quit\n");

    api->print("[1/4] RGB bars and gradients... ");
    stage_rgb(api, w, h);
    api->print("OK\n");
    if (wait_stage(api, &esc))
        goto done;

    if (stage_bench(api, w, h, &esc)) {
        if (esc)
            goto done;
    } else if (wait_stage(api, &esc)) {
        goto done;
    }

    if (stage_wireframe(api, w, h, &esc)) {
        if (esc)
            goto done;
    }

    stage_glyphs(api, w, h);
    if (wait_stage(api, &esc))
        goto done;

    api->print("displaytest: complete\n");
done:
    api->fill_rect(0, 0, w, h, 0x00000000u);
    if (api->clear)
        api->clear();
    return esc ? 1 : 0;
}
