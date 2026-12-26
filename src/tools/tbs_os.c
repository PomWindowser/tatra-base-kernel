/*
 * tbs_os.c - Builtins exposed to .tbs scripts on top of the TAT syscalls.
 *
 * Everything here is a thin generic primitive: console and framebuffer
 * drawing, non-blocking/blocking keyboard reads, millisecond ticks, sleeping,
 * pseudo-random numbers, integer LUT trigonometry, arrays and strings. Game
 * logic stays in .tbs source. Dispatch uses a small descriptor table so
 * adding a primitive does not grow a monolithic switch.
 *
 * Author: PomWindowser, 2026
 */
#include "tbs.h"

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int arg_int(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                   int index, int *out)
{
    if (index >= argc) {
        tbs_runtime_error(rt, 0, "missing integer argument");
        return -1;
    }
    if (args[index].type != VT_INT && args[index].type != VT_BOOL) {
        tbs_runtime_error(rt, 0, "argument must be an integer");
        return -1;
    }
    *out = args[index].u.i;
    return 0;
}

static int arg_uint(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                    int index, unsigned int *out)
{
    int v;
    if (arg_int(rt, args, argc, index, &v) != 0)
        return -1;
    *out = (unsigned int)v;
    return 0;
}

static struct tbs_str *arg_str(struct tbs_runtime *rt, struct tbs_value *args,
                               int argc, int index)
{
    if (index >= argc || args[index].type != VT_STR || !args[index].u.s) {
        tbs_runtime_error(rt, 0, "argument must be a string");
        return 0;
    }
    return args[index].u.s;
}

static int print_values(struct tbs_runtime *rt, struct tbs_value *args,
                        int argc, int newline)
{
    int i;
    for (i = 0; i < argc; i++) {
        struct tbs_str *s = tbs_value_to_str(rt->api, args[i]);
        if (!s) {
            tbs_runtime_error(rt, 0, "out of memory printing value");
            return -1;
        }
        if (i > 0)
            rt->api->putchar(' ');
        rt->api->print(s->data);
        {
            struct tbs_value tmp;
            tmp.type = VT_STR;
            tmp.u.s = s;
            tbs_val_release(rt->api, &tmp);
        }
    }
    if (newline)
        rt->api->putchar('\n');
    return 0;
}

static int b_print(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                   struct tbs_value *out)
{
    (void)out;
    return print_values(rt, args, argc, 1);
}

static int b_write(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                   struct tbs_value *out)
{
    (void)out;
    return print_values(rt, args, argc, 0);
}

static int b_clear(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                   struct tbs_value *out)
{
    (void)rt; (void)args; (void)argc; (void)out;
    rt->api->clear();
    return 0;
}

static int b_gclear(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                    struct tbs_value *out)
{
    unsigned int color, w = 0, h = 0, bpp = 0, pitch = 0;
    (void)out;
    if (arg_uint(rt, args, argc, 0, &color) != 0)
        return -1;
    if (rt->api->get_screen_info(&w, &h, &bpp, &pitch) != 0 || !w || !h) {
        tbs_runtime_error(rt, 0, "screen geometry unavailable");
        return -1;
    }
    rt->api->fill_rect(0, 0, w, h, color);
    return 0;
}

static int b_locate(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                    struct tbs_value *out)
{
    int x, y;
    (void)out;
    if (arg_int(rt, args, argc, 0, &x) != 0 ||
        arg_int(rt, args, argc, 1, &y) != 0)
        return -1;
    rt->api->console_gotoxy(x, y);
    return 0;
}

static int b_color(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                   struct tbs_value *out)
{
    int fg, bg;
    (void)out;
    if (arg_int(rt, args, argc, 0, &fg) != 0 ||
        arg_int(rt, args, argc, 1, &bg) != 0)
        return -1;
    rt->api->set_console_color((unsigned int)fg, (unsigned int)bg);
    return 0;
}

static int b_pixel(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                   struct tbs_value *out)
{
    int x, y;
    unsigned int c;
    (void)out;
    if (arg_int(rt, args, argc, 0, &x) != 0 ||
        arg_int(rt, args, argc, 1, &y) != 0 ||
        arg_uint(rt, args, argc, 2, &c) != 0)
        return -1;
    rt->api->set_pixel((unsigned int)x, (unsigned int)y, c);
    return 0;
}

static int b_line(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                  struct tbs_value *out)
{
    int x0, y0, x1, y1, dx, dy, sx, sy, err;
    unsigned int c, screen_w = 0, screen_h = 0, bpp = 0, pitch = 0;
    (void)out;
    if (arg_int(rt, args, argc, 0, &x0) != 0 ||
        arg_int(rt, args, argc, 1, &y0) != 0 ||
        arg_int(rt, args, argc, 2, &x1) != 0 ||
        arg_int(rt, args, argc, 3, &y1) != 0 ||
        arg_uint(rt, args, argc, 4, &c) != 0)
        return -1;
    if (rt->api->get_screen_info(&screen_w, &screen_h, &bpp, &pitch) != 0 ||
        !screen_w || !screen_h || screen_w > 32767u || screen_h > 32767u) {
        tbs_runtime_error(rt, 0, "screen geometry unavailable for line");
        return -1;
    }
    if (x0 < 0 || y0 < 0 || x1 < 0 || y1 < 0 ||
        (unsigned int)x0 >= screen_w || (unsigned int)x1 >= screen_w ||
        (unsigned int)y0 >= screen_h || (unsigned int)y1 >= screen_h) {
        tbs_runtime_error(rt, 0, "line coordinates out of screen bounds");
        return -1;
    }
    dx = x1 > x0 ? x1 - x0 : x0 - x1;
    sx = x0 < x1 ? 1 : -1;
    dy = y1 > y0 ? y0 - y1 : y1 - y0;
    sy = y0 < y1 ? 1 : -1;
    err = dx + dy;
    for (;;) {
        rt->api->set_pixel((unsigned int)x0, (unsigned int)y0, c);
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
    return 0;
}

static int b_rect(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                  struct tbs_value *out)
{
    int x, y, w, h;
    unsigned int c;
    (void)out;
    if (arg_int(rt, args, argc, 0, &x) != 0 ||
        arg_int(rt, args, argc, 1, &y) != 0 ||
        arg_int(rt, args, argc, 2, &w) != 0 ||
        arg_int(rt, args, argc, 3, &h) != 0 ||
        arg_uint(rt, args, argc, 4, &c) != 0)
        return -1;
    if (w < 0 || h < 0) {
        tbs_runtime_error(rt, 0, "rect size must not be negative");
        return -1;
    }
    rt->api->fill_rect((unsigned int)x, (unsigned int)y, (unsigned int)w,
                       (unsigned int)h, c);
    return 0;
}

static int b_text(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                  struct tbs_value *out)
{
    int x, y;
    unsigned int fg, bg;
    struct tbs_str *s;
    unsigned int i;
    (void)out;
    if (arg_int(rt, args, argc, 0, &x) != 0 ||
        arg_int(rt, args, argc, 1, &y) != 0)
        return -1;
    s = arg_str(rt, args, argc, 2);
    if (!s)
        return -1;
    if (arg_uint(rt, args, argc, 3, &fg) != 0 ||
        arg_uint(rt, args, argc, 4, &bg) != 0)
        return -1;
    for (i = 0; i < s->len; i++)
        rt->api->draw_glyph((unsigned int)x + i * 12u, (unsigned int)y,
                            s->data[i], fg, bg);
    return 0;
}

static int b_width(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                   struct tbs_value *out)
{
    unsigned int w = 0, h = 0, bpp = 0, pitch = 0;
    (void)args; (void)argc;
    if (rt->api->get_screen_info(&w, &h, &bpp, &pitch) != 0) {
        tbs_runtime_error(rt, 0, "screen geometry unavailable");
        return -1;
    }
    *out = tbs_val_int((int)w);
    return 0;
}

static int b_height(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                    struct tbs_value *out)
{
    unsigned int w = 0, h = 0, bpp = 0, pitch = 0;
    (void)args; (void)argc;
    if (rt->api->get_screen_info(&w, &h, &bpp, &pitch) != 0) {
        tbs_runtime_error(rt, 0, "screen geometry unavailable");
        return -1;
    }
    *out = tbs_val_int((int)h);
    return 0;
}

static int b_key(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                 struct tbs_value *out)
{
    (void)args; (void)argc;
    *out = tbs_val_int((int)rt->api->read_key());
    return 0;
}

static int b_waitkey(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                     struct tbs_value *out)
{
    (void)args; (void)argc;
    *out = tbs_val_int(rt->api->wait_key());
    return 0;
}

static int b_ticks(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                   struct tbs_value *out)
{
    (void)args; (void)argc;
    *out = tbs_val_int((int)rt->api->ticks());
    return 0;
}

static int b_sleep(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                   struct tbs_value *out)
{
    int ms;
    unsigned int start;
    (void)out;
    if (arg_int(rt, args, argc, 0, &ms) != 0)
        return -1;
    if (ms < 0) {
        tbs_runtime_error(rt, 0, "sleep duration must not be negative");
        return -1;
    }
    start = rt->api->ticks();
    while ((rt->api->ticks() - start) < (unsigned int)ms)
        ;
    return 0;
}

static int b_rnd(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                 struct tbs_value *out)
{
    int max;
    if (arg_int(rt, args, argc, 0, &max) != 0)
        return -1;
    if (max <= 0) {
        tbs_runtime_error(rt, 0, "rnd maximum must be positive");
        return -1;
    }
    rt->rng = rt->rng * 1664525u + 1013904223u;
    *out = tbs_val_int((int)((rt->rng >> 8) % (unsigned int)max));
    return 0;
}

static const int sin_lut[91] = {
    0, 17, 35, 52, 70, 87, 105, 122, 139, 156, 174, 191, 208, 225, 242,
    259, 276, 292, 309, 326, 342, 358, 375, 391, 407, 423, 438, 454, 469,
    485, 500, 515, 530, 545, 559, 574, 588, 602, 616, 629, 643, 656, 669,
    682, 695, 707, 719, 731, 743, 755, 766, 777, 788, 799, 809, 819, 829,
    839, 848, 857, 866, 875, 883, 891, 899, 906, 914, 921, 927, 934, 940,
    946, 951, 956, 961, 966, 970, 974, 978, 982, 985, 988, 990, 993, 995,
    997, 998, 999, 999, 1000, 1000
};

static int sin_deg(int deg)
{
    int d = deg % 360;
    if (d < 0)
        d += 360;
    if (d <= 90)
        return sin_lut[d];
    if (d <= 180)
        return sin_lut[180 - d];
    if (d <= 270)
        return -sin_lut[d - 180];
    return -sin_lut[360 - d];
}

static int b_sin(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                 struct tbs_value *out)
{
    int deg;
    if (arg_int(rt, args, argc, 0, &deg) != 0)
        return -1;
    *out = tbs_val_int(sin_deg(deg));
    return 0;
}

static int b_cos(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                 struct tbs_value *out)
{
    int deg;
    if (arg_int(rt, args, argc, 0, &deg) != 0)
        return -1;
    *out = tbs_val_int(sin_deg((int)((unsigned int)deg + 90u)));
    return 0;
}

static int b_abs(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                 struct tbs_value *out)
{
    int x;
    if (arg_int(rt, args, argc, 0, &x) != 0)
        return -1;
    *out = tbs_val_int(x < 0 ? (int)(0u - (unsigned int)x) : x);
    return 0;
}

static int b_min(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                 struct tbs_value *out)
{
    int a, b;
    if (arg_int(rt, args, argc, 0, &a) != 0 ||
        arg_int(rt, args, argc, 1, &b) != 0)
        return -1;
    *out = tbs_val_int(a < b ? a : b);
    return 0;
}

static int b_max(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                 struct tbs_value *out)
{
    int a, b;
    if (arg_int(rt, args, argc, 0, &a) != 0 ||
        arg_int(rt, args, argc, 1, &b) != 0)
        return -1;
    *out = tbs_val_int(a > b ? a : b);
    return 0;
}

static int b_isqrt(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                   struct tbs_value *out)
{
    int n;
    unsigned int x, r = 0, bit = 1u << 30;
    if (arg_int(rt, args, argc, 0, &n) != 0)
        return -1;
    if (n < 0) {
        tbs_runtime_error(rt, 0, "isqrt of negative value");
        return -1;
    }
    x = (unsigned int)n;
    while (bit > x)
        bit >>= 2;
    while (bit) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    *out = tbs_val_int((int)r);
    return 0;
}

static int b_array(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                   struct tbs_value *out)
{
    int n;
    struct tbs_array *a;
    if (arg_int(rt, args, argc, 0, &n) != 0)
        return -1;
    if (n < 0 || n > (int)TBS_MAX_ARRAY) {
        tbs_runtime_error(rt, 0, "array length out of range");
        return -1;
    }
    a = tbs_array_new(rt->api, n);
    if (!a) {
        tbs_runtime_error(rt, 0, "out of memory creating array");
        return -1;
    }
    *out = tbs_val_arr(a);
    return 0;
}

static int b_array2(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                    struct tbs_value *out)
{
    int rows, cols, y, x;
    struct tbs_array *grid;
    if (arg_int(rt, args, argc, 0, &rows) != 0 ||
        arg_int(rt, args, argc, 1, &cols) != 0)
        return -1;
    if (rows < 0 || cols < 0 || rows > 512 ||
        (unsigned int)rows * (unsigned int)cols > TBS_MAX_ARRAY) {
        tbs_runtime_error(rt, 0, "2D array size out of range");
        return -1;
    }
    grid = tbs_array_new(rt->api, rows);
    if (!grid) {
        tbs_runtime_error(rt, 0, "out of memory creating 2D array");
        return -1;
    }
    for (y = 0; y < rows; y++) {
        struct tbs_array *row = tbs_array_new(rt->api, cols);
        if (!row) {
            struct tbs_value tmp;
            tmp.type = VT_ARR;
            tmp.u.a = grid;
            tbs_val_release(rt->api, &tmp);
            tbs_runtime_error(rt, 0, "out of memory creating 2D array");
            return -1;
        }
        tbs_val_release(rt->api, &grid->items[y]);
        grid->items[y].type = VT_ARR;
        grid->items[y].u.a = row;
    }
    (void)x;
    *out = tbs_val_arr(grid);
    return 0;
}

static int b_str(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                 struct tbs_value *out)
{
    struct tbs_str *s;
    if (argc < 1) {
        tbs_runtime_error(rt, 0, "str expects a value");
        return -1;
    }
    s = tbs_value_to_str(rt->api, args[0]);
    if (!s) {
        tbs_runtime_error(rt, 0, "out of memory converting to string");
        return -1;
    }
    out->type = VT_STR;
    out->u.s = s;
    return 0;
}

static int b_len(struct tbs_runtime *rt, struct tbs_value *args, int argc,
                 struct tbs_value *out)
{
    if (argc < 1) {
        tbs_runtime_error(rt, 0, "len expects a value");
        return -1;
    }
    if (args[0].type == VT_STR && args[0].u.s) {
        *out = tbs_val_int((int)args[0].u.s->len);
        return 0;
    }
    if (args[0].type == VT_ARR && args[0].u.a) {
        *out = tbs_val_int(args[0].u.a->len);
        return 0;
    }
    tbs_runtime_error(rt, 0, "len expects a string or array");
    return -1;
}

struct tbs_builtin {
    const char *name;
    int min_args;
    int max_args; /* -1 means variadic */
    int (*fn)(struct tbs_runtime *, struct tbs_value *, int,
              struct tbs_value *);
};

static const struct tbs_builtin builtins[] = {
    { "print", 0, -1, b_print },
    { "echo", 0, -1, b_print },
    { "write", 0, -1, b_write },
    { "clear", 0, 0, b_clear },
    { "gclear", 1, 1, b_gclear },
    { "locate", 2, 2, b_locate },
    { "color", 2, 2, b_color },
    { "pixel", 3, 3, b_pixel },
    { "line", 5, 5, b_line },
    { "rect", 5, 5, b_rect },
    { "text", 5, 5, b_text },
    { "width", 0, 0, b_width },
    { "height", 0, 0, b_height },
    { "key", 0, 0, b_key },
    { "waitkey", 0, 0, b_waitkey },
    { "ticks", 0, 0, b_ticks },
    { "sleep", 1, 1, b_sleep },
    { "rnd", 1, 1, b_rnd },
    { "sin", 1, 1, b_sin },
    { "cos", 1, 1, b_cos },
    { "abs", 1, 1, b_abs },
    { "min", 2, 2, b_min },
    { "max", 2, 2, b_max },
    { "isqrt", 1, 1, b_isqrt },
    { "array", 1, 1, b_array },
    { "array2", 2, 2, b_array2 },
    { "str", 1, 1, b_str },
    { "len", 1, 1, b_len },
};

int tbs_builtin_call(struct tbs_runtime *rt, const struct tbs_node *call,
                     struct tbs_value *args, int argc, struct tbs_value *out)
{
    unsigned int i;
    for (i = 0; i < sizeof(builtins) / sizeof(builtins[0]); i++) {
        const struct tbs_builtin *b = &builtins[i];
        if (!str_eq(call->name, b->name))
            continue;
        if (argc < b->min_args || (b->max_args >= 0 && argc > b->max_args)) {
            tbs_runtime_error(rt, call->line,
                              "wrong number of arguments to builtin");
            return -1;
        }
        if (b->fn(rt, args, argc, out) != 0) {
            if (rt->err.set && rt->err.line == 0)
                rt->err.line = call->line;
            return -1;
        }
        return 1;
    }
    return 0;
}
