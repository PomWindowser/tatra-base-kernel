/*
 * i.tat - One-screen system identity.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    api->print("system:   "); api->print(api->version()); api->print("\n");
    api->print("mode:     "); api->print(api->cpu_mode()); api->print("\n");
    api->print("cores:    "); t_print_u32(api, api->cpu_count());
    api->print(" (core "); t_print_u32(api, api->core_id()); api->print(")\n");
    api->print("ring:     "); t_print_u32(api, api->current_ring()); api->print("\n");
    api->print("task:     "); api->print(api->current_task()); api->print("\n");
    api->print("uptime:   "); t_print_u32(api, api->ticks() / 1000u);
    api->print(" s ("); t_print_u32(api, api->ticks()); api->print(" ticks)\n");
    api->print("heap:     "); t_print_u32(api, api->heap_used());
    api->print(" / "); t_print_u32(api, api->heap_total()); api->print(" bytes\n");
    return 0;
}
