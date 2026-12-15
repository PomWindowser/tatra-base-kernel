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

int tool_main(struct tat_api *api, int argc, char **argv);

/* The flat loader jumps to TOOL_ADDR, not to the ELF entry field, so _start has
 * to be the first bytes of the image. app.ld already places .text.boot first. */
__attribute__((section(".text.boot"), used)) int _start(void)
{
    struct tat_api *api = tat_api();
    if (!api || api->abi != TAT_API_ABI || api->size < sizeof(struct tat_api))
        return 1;
    return tool_main(api, api->argc, api->argv);
}

#endif
