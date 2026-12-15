/*
 * say.tat - Echo the remaining arguments.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    int i;
    for (i = 1; i < argc; i++) {
        if (i > 1)
            api->putchar(' ');
        api->print(argv[i]);
    }
    api->putchar('\n');
    return 0;
}
