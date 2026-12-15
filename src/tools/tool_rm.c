/*
 * rm.tat - Remove an entry or a class of folders in the current directory.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    const char *name = 0;
    unsigned int flags = 0;
    int i;

    for (i = 1; i < argc; i++) {
        if (t_streq(argv[i], "-f"))
            flags |= TAT_RM_FORCE;
        else if (t_streq(argv[i], "-a"))
            flags |= TAT_RM_ALL;
        else if (t_streq(argv[i], "-h"))
            flags |= TAT_RM_HIDDEN;
        else if (t_streq(argv[i], "-nh"))
            flags |= TAT_RM_VISIBLE;
        else if (!name)
            name = argv[i];
    }

    if (flags & TAT_RM_ALL) {
        if (api->remove(name ? name : ".", flags) != 0) {
            api->print("rm: nothing matched\n");
            return 1;
        }
        return 0;
    }
    if (!name) {
        api->print("usage: rm <name> [-f] | rm -a [-h|-nh] [-f]\n");
        return 1;
    }
    if (api->remove(name, flags) != 0) {
        api->print("rm: cannot remove ");
        api->print(name);
        api->print(" (use -f for non-empty or hidden targets)\n");
        return 1;
    }
    return 0;
}
