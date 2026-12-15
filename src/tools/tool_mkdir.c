/*
 * mkdir.tat - Create a folder, optionally hidden.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    const char *name = 0;
    int hidden = 0;
    int i;

    for (i = 1; i < argc; i++) {
        if (t_streq(argv[i], "-h"))
            hidden = 1;
        else if (!name)
            name = argv[i];
    }
    if (!name) {
        api->print("usage: mkdir <name> [-h]\n");
        return 1;
    }
    if (api->mkdir(name, hidden) != 0) {
        api->print("mkdir: cannot create ");
        api->print(name);
        api->putchar('\n');
        return 1;
    }
    return 0;
}
