/*
 * passwd.tat - Change a Tatra account password.
 *
 * A regular user changing their own password must enter the current password
 * first. Administrators and sudo sessions may reset any account without the
 * old password. Every password prompt is silent and never echoes characters,
 * mask marks or backspace glyphs.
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
    char old_password[64];
    char new_password[64];
    char confirm[64];
    const char *target;
    int need_old;
    int rc;

    if (argc > 2) {
        api->print("usage: passwd [user]\n");
        return 1;
    }
    target = (argc == 2 && argv[1] && argv[1][0]) ? argv[1] : api->current_user();
    if (!target || !target[0]) {
        api->print("passwd: no current user\n");
        return 1;
    }
    old_password[0] = '\0';
    need_old = t_streq(target, api->current_user()) &&
               !api->is_admin() && !api->sudo_active();
    if (need_old) {
        api->print("Current password: ");
        if (t_read_line(api, old_password, sizeof(old_password), 1) < 0) {
            api->print("cancelled\n");
            return 1;
        }
    }
    api->print("New password: ");
    if (t_read_line(api, new_password, sizeof(new_password), 1) < 0) {
        wipe(old_password, sizeof(old_password));
        api->print("cancelled\n");
        return 1;
    }
    if (!new_password[0]) {
        wipe(old_password, sizeof(old_password));
        api->print("password cannot be empty\n");
        return 1;
    }
    api->print("Confirm new password: ");
    if (t_read_line(api, confirm, sizeof(confirm), 1) < 0) {
        wipe(old_password, sizeof(old_password));
        wipe(new_password, sizeof(new_password));
        api->print("cancelled\n");
        return 1;
    }
    if (!t_streq(new_password, confirm)) {
        wipe(old_password, sizeof(old_password));
        wipe(new_password, sizeof(new_password));
        wipe(confirm, sizeof(confirm));
        api->print("passwords do not match\n");
        return 1;
    }
    rc = api->users_passwd(target, old_password, new_password);
    wipe(old_password, sizeof(old_password));
    wipe(new_password, sizeof(new_password));
    wipe(confirm, sizeof(confirm));
    if (rc == 0) {
        api->print("password updated for ");
        api->print(target);
        api->putchar('\n');
        return 0;
    }
    if (rc == -2) {
        api->print("sudo or administrator required to change another account's password\n");
    } else {
        api->print("incorrect current password or unknown account\n");
    }
    return 1;
}
