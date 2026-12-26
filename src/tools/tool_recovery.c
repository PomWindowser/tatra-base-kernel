/*
 * recovery.tat - Ask the next boot to open the recovery menu.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;

    api->request_recovery();
    api->print("recovery flag set; rebooting into recovery menu...\n");
    api->reboot();
    api->print("recovery: reboot did not happen\n");
    return 1;
}
