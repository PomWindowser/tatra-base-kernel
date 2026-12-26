/*
 * switchacc.tat - Switch the active Tatra account.
 */

#include "tools_common.h"

static void copy_name(char *dst, const char *src, unsigned int cap)
{
    unsigned int i = 0;
    while (i + 1u < cap && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void clear_text(char *text, unsigned int cap)
{
    unsigned int i;
    for (i = 0; i < cap; i++)
        text[i] = '\0';
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    char name[20];
    char password[64];

    if (argc > 2) {
        api->print("usage: switchacc [user]\n");
        return 1;
    }
    if (argc == 2 && argv[1] && argv[1][0]) {
        copy_name(name, argv[1], sizeof(name));
    } else {
        api->print("Username: ");
        if (t_read_line(api, name, sizeof(name), 0) < 0)
            return 1;
    }
    if (t_streq(name, "guest")) {
        if (api->login(name, "") != 0)
            return 1;
        api->print("okay\n");
        return 0;
    }
    api->print("Password: ");
    if (t_read_line(api, password, sizeof(password), 1) < 0) {
        api->print("Account switch cancelled.\n");
        return 1;
    }
    if (api->login(name, password) != 0) {
        clear_text(password, sizeof(password));
        api->print("Account switch failed.\n");
        return 1;
    }
    clear_text(password, sizeof(password));
    api->print("Switched to ");
    api->print(api->current_user());
    if (api->is_admin())
        api->print(" (administrator)");
    api->putchar('\n');
    return 0;
}
