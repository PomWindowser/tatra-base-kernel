/*
 * shutdown.tat - Power off via ACPI with the legacy-port fallback.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    api->print("shutting down...\n");
    api->shutdown();
    return 0;
}
