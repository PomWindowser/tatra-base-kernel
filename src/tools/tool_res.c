/*
 * res.tat - Query or switch resolution through the kernel VBE trampoline.
 *
 * Usage: res              show current mode and available 32bpp modes
 *        res list         same as above
 *        res 1920x1080    switch to an exact 32bpp LFB mode
 *
 * Author: PomWindowser, 2026
 */
#include "tools_common.h"

static void print_hex32(struct tat_api *api, unsigned int value)
{
    static const char digits[] = "0123456789abcdef";
    int shift;

    api->print("0x");
    for (shift = 28; shift >= 0; shift -= 4)
        api->putchar(digits[(value >> shift) & 0xFu]);
}

static void print_current(struct tat_api *api)
{
    unsigned int w = 0, h = 0, bpp = 0, pitch = 0;

    if (api->get_screen_info &&
        api->get_screen_info(&w, &h, &bpp, &pitch) == 0) {
        api->print("resolution: ");
        t_print_u32(api, w);
        api->print("x");
        t_print_u32(api, h);
        api->print("x");
        t_print_u32(api, bpp);
        api->print("\n");
        api->print("pitch: ");
        t_print_u32(api, pitch);
        api->print(" bytes\n");
        api->print("lfb: ");
        print_hex32(api, api->framebuffer_addr ? api->framebuffer_addr() : 0);
        api->print("\n");
    } else {
        api->print("resolution: unknown (display not ready)\n");
    }
}

static void print_modes(struct tat_api *api)
{
    int count;
    int i;

    if (!api->video_mode_count || !api->video_mode_info) {
        api->print("available 32bpp VBE modes: not reported\n");
        return;
    }
    count = api->video_mode_count();
    if (count <= 0) {
        api->print("available 32bpp VBE modes: none reported\n");
        return;
    }
    api->print("available 32bpp VBE modes:\n");
    for (i = 0; i < count; i++) {
        unsigned int w = 0, h = 0, bpp = 0;
        if (api->video_mode_info((unsigned int)i, &w, &h, &bpp) != 0)
            continue;
        api->print("  ");
        t_print_u32(api, w);
        api->print("x");
        t_print_u32(api, h);
        api->print("x");
        t_print_u32(api, bpp);
        api->putchar('\n');
    }
}

static int parse_dimension(const char *arg, unsigned int *pos,
                           unsigned int *value)
{
    unsigned int v = 0;
    unsigned int digits = 0;

    while (arg[*pos] >= '0' && arg[*pos] <= '9') {
        unsigned int d = (unsigned int)(arg[*pos] - '0');
        if (v > (65535u - d) / 10u)
            return -1;
        v = v * 10u + d;
        digits++;
        (*pos)++;
    }
    if (!digits || v == 0)
        return -1;
    *value = v;
    return 0;
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    unsigned int width = 0, height = 0;
    unsigned int pos = 0;
    int ret;

    if (argc < 2 || t_streq(argv[1], "list")) {
        print_current(api);
        print_modes(api);
        return 0;
    }

    if (parse_dimension(argv[1], &pos, &width) != 0 ||
        (argv[1][pos] != 'x' && argv[1][pos] != 'X')) {
        api->print("usage: res [list] | res <WIDTHxHEIGHT>\n");
        return 1;
    }
    pos++;
    if (parse_dimension(argv[1], &pos, &height) != 0 || argv[1][pos] != '\0') {
        api->print("usage: res [list] | res <WIDTHxHEIGHT>\n");
        return 1;
    }

    if (!api->set_resolution) {
        api->print("error: kernel does not expose set_resolution()\n");
        return 1;
    }
    ret = api->set_resolution(width, height, 32);
    if (ret != 0) {
        api->print("error: no usable 32bpp VBE mode for ");
        t_print_u32(api, width);
        api->print("x");
        t_print_u32(api, height);
        api->print(" (INT 0x10 failed or mode unsupported)\n");
        return 1;
    }

    api->print("resolution switched to ");
    t_print_u32(api, width);
    api->print("x");
    t_print_u32(api, height);
    api->print("x32\n");
    return 0;
}
