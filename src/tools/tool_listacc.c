/*
 * listacc.tat - List Tatra accounts.
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    unsigned int index;
    char name[20];
    int admin;

    (void)argc;
    (void)argv;
    for (index = 0; index < TAT_USER_MAX; index++) {
        if (api->users_get(index, name, sizeof(name), &admin) != 0)
            break;
        api->print(name);
        if (admin)
            api->print(" (admin)");
        api->putchar('\n');
    }
    return 0;
}
