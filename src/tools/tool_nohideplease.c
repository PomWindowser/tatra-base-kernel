/*
 * nohideplease.tat - Unlock hidden folders in the normal shell.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    api->unlock_hidden(1);
    api->print("hidden folders are now visible and accessible\n");
    return 0;
}
