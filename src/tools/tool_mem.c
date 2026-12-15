/*
 * mem.tat - Heap and firmware memory report.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    api->print("heap used:  ");
    t_print_u32(api, api->heap_used());
    api->print(" bytes\nheap total: ");
    t_print_u32(api, api->heap_total());
    api->print(" bytes\nphysical memory: ");
    t_print_u32(api, api->memory_kb() / 1024u);
    api->print(" MiB across ");
    t_print_u32(api, api->mmap_count());
    api->print(" E820 entries\n");
    return 0;
}
