/*
 * tools_common.h - Tiny helpers shared by every .tat tool.
 *
 * Tools are separate flat binaries with no libc, so the entry point, string
 * comparison and unsigned printing live here. Nothing platform-specific is
 * allowed in this header: it is compiled against the API header only.
 *
 * Author: PomWindowser, 2026
 */

#ifndef TATRA_TOOLS_COMMON_H
#define TATRA_TOOLS_COMMON_H

#include "tat_api.h"

static inline int t_streq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static inline void t_print_u32(struct tat_api *api, unsigned int value)
{
    char buffer[12];
    int i = 0;
    if (value == 0) {
        api->putchar('0');
        return;
    }
    while (value) {
        buffer[i++] = (char)('0' + (value % 10));
        value /= 10;
    }
    while (i--)
        api->putchar(buffer[i]);
}

/* Read one line through the keyboard API. In secret mode nothing is echoed:
 * no characters, no mask marks and no backspace glyphs, while Backspace still
 * edits the buffer and Enter still finishes the line. */
static inline int t_read_line(struct tat_api *api, char *out, unsigned int cap,
                              int secret)
{
    unsigned int len = 0;
    if (!out || cap < 2)
        return -1;
    out[0] = '\0';
    for (;;) {
        unsigned int key = api->read_key();
        if (!key)
            continue;
        if (key == 0x1Bu)
            return -1;
        if (key == '\n' || key == '\r') {
            out[len] = '\0';
            api->putchar('\n');
            return (int)len;
        }
        if (key == 0x08u || key == 0x7Fu) {
            if (len) {
                len--;
                if (!secret) {
                    api->putchar('\b');
                    api->putchar(' ');
                    api->putchar('\b');
                }
            }
            continue;
        }
        if (key < 0x20u || key > 0x7Eu)
            continue;
        if (len + 1u >= cap)
            continue;
        out[len++] = (char)key;
        if (!secret)
            api->putchar((char)key);
    }
}

/* Runs a tool by name, forwarding the arguments given to this one. Aliases
 * such as newuser reach the real command through the kernel, which owns the
 * tool loader. */
static inline int t_forward(struct tat_api *api, const char *tool, int argc,
                            char **argv)
{
    const char *args[TAT_MAX_ARGS];
    int i;
    int count = argc < TAT_MAX_ARGS ? argc : TAT_MAX_ARGS;

    for (i = 0; i < count; i++)
        args[i] = argv[i] ? argv[i] : "";
    return api->run_tool(tool, count, args);
}

int tool_main(struct tat_api *api, int argc, char **argv);

/* The flat loader jumps to TOOL_ADDR, not to the ELF entry field, so _start has
 * to be the first bytes of the image. app.ld already places .text.boot first. */
__attribute__((section(".text.boot"), used)) int _start(void)
{
    struct tat_api *api = tat_api();
    if (!api || api->abi != TAT_API_ABI || api->size < sizeof(struct tat_api)) {
        /* Only touch the console pointer when the table says it is present. */
        if (api && api->print &&
            api->size >= __builtin_offsetof(struct tat_api, print) +
                              sizeof(api->print))
            api->print("tool: incompatible TAT API\n");
        return 1;
    }
    return tool_main(api, api->argc, api->argv);
}

#endif
