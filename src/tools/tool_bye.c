/*
 * bye.tat - Stop and reap a named task; the shell itself stays open.
 *
 * Protected tasks (shell, krnl.tat, tbdg.to, bye) can only be stopped after an
 * administrator or sudo has authorised the session.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    const char *target = 0;
    int force = 0;
    int i;
    int rc;

    for (i = 1; i < argc; i++) {
        if (t_streq(argv[i], "-f")) {
            force = 1;
        } else if (!target) {
            target = argv[i];
        } else {
            api->print("usage: bye <taskname> [-f] | bye -f <taskname>\n");
            return 1;
        }
    }
    if (!target) {
        api->print("usage: bye <taskname> [-f] | bye -f <taskname>\n");
        return 1;
    }
    rc = force ? api->stop_task_force(target) : api->stop_task(target);
    if (rc == 0) {
        api->print(force ? "force-stopped task: " : "stopped task: ");
        api->print(target);
        api->putchar('\n');
        return 0;
    }
    if (rc == -3) {
        api->print("sudo required to stop protected task: ");
        api->print(target);
        api->putchar('\n');
        return 1;
    }
    if (rc == -2) {
        api->print("cannot stop protected or current task: ");
        api->print(target);
        api->putchar('\n');
        return 1;
    }
    api->print("no such task: ");
    api->print(target);
    api->putchar('\n');
    return 1;
}
