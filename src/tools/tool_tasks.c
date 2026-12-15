/*
 * tasks.tat - Print the run queue and its ring assignment.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    api->print_tasks();
    return 0;
}
