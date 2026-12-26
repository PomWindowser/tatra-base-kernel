/*
 * hello.tat - Start a .tat image as a background Ring 3 user process.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    char name[16];
    int id;

    if (argc != 2) {
        api->print("usage: hello <tasklocation>\n");
        return 1;
    }
    name[0] = '\0';
    id = api->spawn_task(argv[1], name, sizeof(name));
    if (id > 0) {
        api->print("task started: ID ");
        t_print_u32(api, (unsigned int)id);
        api->print(" name ");
        api->print(name);
        api->putchar('\n');
        return 0;
    }
    if (id == -1) {
        api->print("hello: task file not found: ");
        api->print(argv[1]);
        api->putchar('\n');
    } else if (id == -3) {
        api->print("hello: no free task slots\n");
    } else if (id == -4) {
        api->print("hello: not enough memory for task stack or image\n");
    } else if (id == -5) {
        api->print("hello: another Ring 3 process already owns the tool window\n");
    } else {
        api->print("hello: not a valid .tat binary: ");
        api->print(argv[1]);
        api->putchar('\n');
    }
    return 1;
}
