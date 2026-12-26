/*
 * help.tat - Command overview for the shell.
 *
 * The table is the single source of truth for both the page count and the
 * printed rows, so a page can never claim entries it does not list.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

struct help_entry {
    const char *name;
    const char *usage;
    const char *description;
};

static const struct help_entry help_entries[] = {
    { "help", "help [1|2]", "show this command list page" },
    { "ls", "ls [-h|-nh] [path]", "list files; ls -a [-h|-nh] sets the persistent filter" },
    { "cd", "cd <path>", "change folder; cd <DRIVE>: switches to that drive root" },
    { "mkdir", "mkdir <name> [-h]", "create a folder, hidden with -h" },
    { "mdir", "mdir <name> -h|-nh", "set or clear a folder's hidden bit" },
    { "rm", "rm <name> [-f] | rm -a [-h|-nh]", "remove entries or hidden folders in the target" },
    { "copy", "copy <src> [dst] | copy -a [dst]", "copy items or save resolved paths to the clipboard" },
    { "paste", "paste", "copy clipboard items into the current folder" },
    { "write", "write [file]", "open the full-screen text editor" },
    { "playvideo", "playvideo <path>", "stream an AVI clip with measured FPS on screen" },
    { "run", "run <script.tbs> [args...]", "interpret a Tatra Basic Script file" },
    { "drivescan", "drivescan", "list attached drives and their letters" },
    { "modifydrive", "modifydrive <DRIVE> -nh|-h|-w", "publish, hide or wipe a volume" },
    { "login", "login [user]", "sign in to a Tatra account" },
    { "logout", "logout", "return to the guest session" },
    { "switchacc", "switchacc [user]", "switch to another account" },
    { "sudo", "sudo <command> [args...]", "authenticate, then run one command" },
    { "passwd", "passwd [user]", "change an account password" },
    { "useradd", "useradd <name>", "create a regular user" },
    { "adminadd", "adminadd <name>", "create an administrator (sudo required)" },
    { "userdel", "userdel <name>", "delete a user" },
    { "listacc", "listacc", "list accounts and administrator status" },
    { "nohideplease", "nohideplease", "unlock hidden folders in this shell" },
    { "yeshideplease", "yeshideplease", "lock hidden folders again" },
    { "mem", "mem", "heap and firmware memory report" },
    { "i", "i", "system identity, ring, task and uptime" },
    { "mode", "mode", "system mode, version, cores and uptime" },
    { "tasks", "tasks", "show scheduler tasks and their actual CPU rings" },
    { "hello", "hello <path>", "start a .tat image as a background Ring 3 task" },
    { "bye", "bye <task> [-f]", "stop and reap a task" },
    { "fuck", "fuck <path> | fuck rm <path> [-a] | fuck task <name>", "force-remove an entry or stop a task" },
    { "say", "say <text...>", "echo text" },
    { "res", "res [list|WIDTHxHEIGHT]", "list or switch 32 bpp display modes" },
    { "color", "color <mode>", "set the console color transform" },
    { "drivertest", "drivertest", "check the loaded display driver" },
    { "displaytest", "displaytest", "run the four-stage visual display test" },
    { "time", "time | time -s ...", "show or set the RTC" },
    { "recovery", "recovery", "request a reboot into recovery" },
    { "panic", "panic", "run the recoverable panic demo" },
    { "reboot", "reboot", "reboot the machine" },
    { "shutdown", "shutdown", "power off the machine" },
    { "newuser", "newuser <name>", "alias for useradd" },
    { "deluser", "deluser <name>", "alias for userdel" },
    { "delete", "delete <name>", "alias for userdel" },
};

#define HELP_PER_PAGE 22u

static unsigned int help_page_count(void)
{
    unsigned int total = (unsigned int)(sizeof(help_entries) / sizeof(help_entries[0]));
    return (total + HELP_PER_PAGE - 1u) / HELP_PER_PAGE;
}

static void print_page_header(struct tat_api *api, unsigned int page,
                              unsigned int pages, unsigned int count,
                              unsigned int total)
{
    api->print("Tatra OS 0.2.0-Krivan-Preview - shell commands\n");
    api->print("Page ");
    t_print_u32(api, page);
    api->print(" of ");
    t_print_u32(api, pages);
    api->print(" (");
    t_print_u32(api, count);
    api->print(" shown, ");
    t_print_u32(api, total);
    api->print(" registered)\n");
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    unsigned int page = 1u;
    unsigned int pages = help_page_count();
    unsigned int total = (unsigned int)(sizeof(help_entries) / sizeof(help_entries[0]));
    unsigned int first;
    unsigned int end;
    unsigned int i;

    if (argc > 2 || (argc == 2 &&
        (!argv[1] || argv[1][0] < '1' || argv[1][0] > '9' || argv[1][1]))) {
        api->print("usage: help [1|2]\n");
        return 1;
    }
    if (argc == 2)
        page = (unsigned int)(argv[1][0] - '0');
    if (page < 1u || page > pages) {
        api->print("usage: help [1|2]\n");
        return 1;
    }

    first = (page - 1u) * HELP_PER_PAGE;
    end = first + HELP_PER_PAGE;
    if (end > total)
        end = total;
    print_page_header(api, page, pages, end - first, total);
    for (i = first; i < end; i++) {
        api->print("  ");
        api->print(help_entries[i].name);
        api->print(" - ");
        api->print(help_entries[i].usage);
        api->print(": ");
        api->print(help_entries[i].description);
        api->putchar('\n');
    }
    return 0;
}
