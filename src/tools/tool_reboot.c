/*
 * reboot.tat - Reboot through the 8042 reset line with a triple-fault fallback.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    api->print("rebooting...\n");
    api->reboot();
    return 0;
}
