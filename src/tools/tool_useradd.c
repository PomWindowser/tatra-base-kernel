/*
 * useradd.tat - Create a regular Tatra user account.
 *
 * The password and its confirmation are read with no echo at all. Creating an
 * account after the first-boot wizard needs administrator or sudo authority;
 * the kernel checks that and creates C:/norm/users/<name>.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

static void wipe(char *text, unsigned int cap)
{
    unsigned int i;
    for (i = 0; i < cap; i++)
        text[i] = '\0';
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    char password[64];
    char confirm[64];
    const char *name;
    const char *cmd;
    int rc;

    cmd = (argc > 0 && argv[0]) ? argv[0] : "useradd";
    if (argc != 2 || !argv[1] || !argv[1][0]) {
        api->print("usage: ");
        api->print(cmd);
        api->print(" <name>\n");
        return 1;
    }
    name = argv[1];
    api->print("Password: ");
    if (t_read_line(api, password, sizeof(password), 1) < 0) {
        api->print("cancelled\n");
        return 1;
    }
    if (!password[0]) {
        api->print("password cannot be empty\n");
        return 1;
    }
    api->print("Confirm password: ");
    if (t_read_line(api, confirm, sizeof(confirm), 1) < 0) {
        wipe(password, sizeof(password));
        api->print("cancelled\n");
        return 1;
    }
    if (!t_streq(password, confirm)) {
        wipe(password, sizeof(password));
        wipe(confirm, sizeof(confirm));
        api->print("passwords do not match\n");
        return 1;
    }
    rc = api->users_add(name, password, 0);
    wipe(password, sizeof(password));
    wipe(confirm, sizeof(confirm));
    if (rc == 0) {
        api->print("user created: ");
        api->print(name);
        api->print("\nhome: C:/norm/users/");
        api->print(name);
        api->putchar('\n');
        return 0;
    }
    if (rc == -2) {
        api->print("sudo required: run `sudo ");
        api->print(cmd);
        api->print(" ");
        api->print(name);
        api->print("`\n");
    } else if (rc == -3) {
        api->print("account table is full\n");
    } else {
        api->print("invalid or existing user name (use 1-19 letters, digits, _ or -)\n");
    }
    return 1;
}
