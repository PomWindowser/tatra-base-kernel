/*
 * color.tat - Set the display color transform.
 * Usage: color normal | monochrome | 16 | 32 | amber | green
 *
 * Author: PomWindowser, 2026
 */
#include "tools_common.h"

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    if (argc < 2) {
        api->print("color mode is not queryable through the tool API\n");
        api->print("use: color normal|monochrome|16|32|amber|green\n");
        return 0;
    }

    char *mode = argv[1];
    unsigned int transform = 0xFF;

    if (streq(mode, "normal") || streq(mode, "32"))      transform = TAT_COLOR_NORMAL;
    else if (streq(mode, "monochrome"))                  transform = TAT_COLOR_MONOCHROME;
    else if (streq(mode, "16"))                          transform = TAT_COLOR_16;
    else if (streq(mode, "amber"))                       transform = TAT_COLOR_AMBER;
    else if (streq(mode, "green"))                       transform = TAT_COLOR_GREEN;

    if (transform == 0xFF) {
        api->print("unknown color mode: ");
        api->print(mode);
        api->print("\nuse: normal, monochrome, 16, 32, amber, green\n");
        return 1;
    }

    if (!api->set_color_mode) {
        api->print("error: kernel lacks set_color_mode() support\n");
        return 1;
    }

    if (api->set_color_mode(transform) != 0) {
        api->print("failed to set color mode\n");
        return 1;
    }

    api->print("color mode set: ");
    api->print(mode);
    api->print("\n");
    return 0;
}