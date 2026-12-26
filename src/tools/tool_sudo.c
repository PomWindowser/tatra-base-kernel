/*
 * sudo.tat - Verify the current administrator's password for a sudo command.
 *
 * The shell runs this tool before a command given as `sudo <command>`. The
 * password prompt reads with no echo at all; a successful check grants sudo
 * authority to the current session until the command finishes or logout.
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
    int rc;

    (void)argc;
    (void)argv;

    if (api->sudo_active()) {
        api->print("sudo: already active\n");
        return 0;
    }
    api->print("Password: ");
    if (t_read_line(api, password, sizeof(password), 1) < 0) {
        api->print("sudo: cancelled\n");
        return 1;
    }
    if (!password[0]) {
        api->print("sudo: password cannot be empty\n");
        return 1;
    }
    rc = api->users_sudo(password);
    wipe(password, sizeof(password));
    if (rc == 0)
        return 0;
    if (rc == -2)
        api->print("sudo: current account is not an administrator\n");
    else
        api->print("sudo: incorrect password\n");
    return 1;
}
