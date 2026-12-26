/*
 * userdel.tat - Delete a Tatra user account and its home folder.
 *
 * Deletion needs administrator or sudo authority. The guest account, the
 * signed-in account and the last remaining administrator cannot be deleted.
 * The tool is also installed as deluser.tat and delete.tat.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    const char *cmd;
    const char *name;
    int rc;

    cmd = (argc > 0 && argv[0]) ? argv[0] : "userdel";
    if (argc != 2 || !argv[1] || !argv[1][0]) {
        api->print("usage: ");
        api->print(cmd);
        api->print(" <name>\n");
        return 1;
    }
    name = argv[1];
    rc = api->users_delete(name);
    if (rc == 0) {
        api->print("user deleted: ");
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
        api->print("cannot delete the last administrator\n");
    } else {
        api->print("cannot delete guest, the current account or an unknown user\n");
    }
    return 1;
}
