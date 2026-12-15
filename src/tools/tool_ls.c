/*
 * ls.tat - List folders with the shell's hidden-folder filter, or change that
 * filter persistently with -a.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    const char *path = 0;
    int all = 0;
    int hidden = 0;
    int visible = 0;
    int i;

    for (i = 1; i < argc; i++) {
        if (t_streq(argv[i], "-a"))
            all = 1;
        else if (t_streq(argv[i], "-h"))
            hidden = 1;
        else if (t_streq(argv[i], "-nh"))
            visible = 1;
        else if (!path)
            path = argv[i];
    }

    if (all) {
        unsigned int mode = TAT_LS_MODE_BOTH;
        if (hidden && !visible)
            mode = TAT_LS_MODE_HIDDEN;
        else if (visible && !hidden)
            mode = TAT_LS_MODE_VISIBLE;
        api->set_ls_mode(mode);
        api->print("ls mode: ");
        api->print(mode == TAT_LS_MODE_HIDDEN ? "hidden folders only" :
                   mode == TAT_LS_MODE_VISIBLE ? "non-hidden folders only" :
                   "hidden and non-hidden folders");
        api->putchar('\n');
        return 0;
    }

    unsigned int flags = 0;
    if (hidden)
        flags |= TAT_LS_HIDDEN;
    if (visible)
        flags |= TAT_LS_VISIBLE;

    if (api->list(path ? path : ".", flags) != 0)
        return 1;
    return 0;
}
