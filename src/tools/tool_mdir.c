/*
 * mdir.tat - Change an existing folder's hidden attribute.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    const char *name = 0;
    int hidden = -1;
    int i;

    for (i = 1; i < argc; i++) {
        if (t_streq(argv[i], "-h"))
            hidden = 1;
        else if (t_streq(argv[i], "-nh"))
            hidden = 0;
        else if (!name)
            name = argv[i];
    }
    if (!name || hidden < 0) {
        api->print("usage: mdir <name> -h | -nh\n");
        return 1;
    }
    if (api->set_hidden(name, hidden) != 0) {
        api->print("mdir: no such folder: ");
        api->print(name);
        api->putchar('\n');
        return 1;
    }
    return 0;
}
