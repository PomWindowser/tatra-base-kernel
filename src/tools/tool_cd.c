/*
 * cd.tat - Change the shell working directory.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    if (argc < 2) {
        char cwd[TAT_PATH_MAX];
        api->get_cwd(cwd, sizeof(cwd));
        api->print(cwd);
        api->putchar('\n');
        return 0;
    }
    if (api->chdir(argv[1]) != 0) {
        api->print("cd: no such directory: ");
        api->print(argv[1]);
        api->putchar('\n');
        return 1;
    }
    return 0;
}
