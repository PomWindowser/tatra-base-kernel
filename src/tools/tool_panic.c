/*
 * panic.tat - Demonstrate a recoverable kernel panic and its return path.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    api->panic("panic.tat requested a recoverable panic", 1);
    api->print("returned from the recoverable panic\n");
    return 0;
}
