/*
 * mode.tat - Compact system mode and status report.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;

    api->print("arch: ");
    api->print(api->cpu_mode());
    api->print("\n");

    api->print("version: ");
    api->print(api->version());
    api->print("\n");

    api->print("cores: ");
    t_print_u32(api, api->cpu_count());
    api->print("\n");

    api->print("uptime: ");
    t_print_u32(api, api->ticks());
    api->print(" ticks\n");

    return 0;
}
