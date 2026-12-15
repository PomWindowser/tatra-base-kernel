/*
 * yeshideplease.tat - Lock hidden folders again.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    api->unlock_hidden(0);
    api->print("hidden folders are locked again\n");
    return 0;
}
