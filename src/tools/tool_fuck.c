/*
 * fuck.tat - Force-remove entries and force-stop tasks.
 *
 * The normal rm and bye tools respect hidden folders and protected tasks.
 * This one does not: removal always carries TAT_RM_FORCE, a bare name is
 * retried in the system folders, and tasks go through stop_task_force.
 * Force is always on, so -f is never needed.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

static void usage(struct tat_api *api)
{
    api->print("usage: fuck <path>            remove a file or folder tree (force is on)\n");
    api->print("       fuck rm <path> [-a]    remove a file or folder tree; -f not needed\n");
    api->print("       fuck task <name>       force-stop a named task; -f not needed\n");
}

static int append_text(char *out, unsigned int cap, const char *text)
{
    unsigned int i = 0;

    while (out[i])
        i++;
    while (*text) {
        if (i + 1u >= cap)
            return -1;
        out[i++] = *text++;
    }
    out[i] = '\0';
    return 0;
}

static int has_slash(const char *path)
{
    while (*path) {
        if (*path == '/')
            return 1;
        path++;
    }
    return 0;
}

static int is_absolute(const char *path)
{
    if (path[0] == '/')
        return 1;
    if ((path[0] >= 'A' && path[0] <= 'Z') ||
        (path[0] >= 'a' && path[0] <= 'z'))
        return path[1] == ':';
    return 0;
}

/* Move the shell out of the way, remove, then put the shell back when the
 * original directory still exists. This is what lets a folder above cwd go. */
static int remove_from_root(struct tat_api *api, const char *path,
                            unsigned int flags)
{
    char cwd[128];
    int rc;

    api->get_cwd(cwd, sizeof(cwd));
    api->chdir("C:/");
    rc = api->remove(path, flags);
    api->chdir(cwd);
    return rc;
}

static int remove_relative(struct tat_api *api, const char *path,
                           unsigned int flags)
{
    char cwd[128];
    char abs[128];
    unsigned int i = 0;

    api->get_cwd(cwd, sizeof(cwd));
    while (cwd[i]) {
        abs[i] = cwd[i];
        i++;
    }
    if (i == 0 || abs[i - 1] != '/') {
        if (i + 1u >= sizeof(abs))
            return -1;
        abs[i++] = '/';
    }
    abs[i] = '\0';
    if (append_text(abs, sizeof(abs), path) != 0)
        return -1;
    return remove_from_root(api, abs, flags);
}

static int remove_any(struct tat_api *api, const char *path, unsigned int flags)
{
    static const char *folders[] = {
        "C:/",
        "C:/sys/",
        "C:/norm/tools/",
        "R:/",
        "R:/sys/",
        "R:/norm/tools/",
    };
    char candidate[128];
    unsigned int i;

    if (api->remove(path, flags) == 0)
        return 0;

    if (is_absolute(path))
        return remove_from_root(api, path, flags);

    /* The target may be the current directory or one of its parents. */
    if (remove_relative(api, path, flags) == 0)
        return 0;

    /* A bare name such as "krnl.tat" is looked up in the system folders. */
    if (has_slash(path))
        return -1;
    for (i = 0; i < sizeof(folders) / sizeof(folders[0]); i++) {
        candidate[0] = '\0';
        if (append_text(candidate, sizeof(candidate), folders[i]) != 0 ||
            append_text(candidate, sizeof(candidate), path) != 0)
            continue;
        if (remove_from_root(api, candidate, flags) == 0) {
            api->print("removed ");
            api->print(candidate);
            api->putchar('\n');
            return 0;
        }
    }
    return -1;
}

static int do_remove(struct tat_api *api, int argc, char **argv, int start)
{
    const char *path = 0;
    unsigned int flags = TAT_RM_FORCE;
    int i;

    for (i = start; i < argc; i++) {
        if (t_streq(argv[i], "-f")) {
            /* Force is always on; keep tolerating -f for old command lines. */
        } else if (t_streq(argv[i], "-a")) {
            flags |= TAT_RM_ALL;
        } else if (t_streq(argv[i], "-h")) {
            flags |= TAT_RM_HIDDEN;
        } else if (t_streq(argv[i], "-nh")) {
            flags |= TAT_RM_VISIBLE;
        } else if (!path) {
            path = argv[i];
        } else {
            usage(api);
            return 1;
        }
    }

    if (!path) {
        if (flags & TAT_RM_ALL) {
            path = ".";
        } else {
            usage(api);
            return 1;
        }
    }
    if (remove_any(api, path, flags) != 0) {
        api->print("fuck: cannot remove ");
        api->print(path);
        api->putchar('\n');
        return 1;
    }
    return 0;
}

static int do_task(struct tat_api *api, int argc, char **argv)
{
    const char *target = 0;
    int i;
    int rc;

    for (i = 2; i < argc; i++) {
        if (t_streq(argv[i], "-f"))
            continue;
        if (!target) {
            target = argv[i];
        } else {
            usage(api);
            return 1;
        }
    }
    if (!target) {
        usage(api);
        return 1;
    }

    /* The kernel task cannot be reaped; stop_task_force panics on it too. */
    if (t_streq(target, "krnl.tat")) {
        api->print("fuck: krnl.tat is the kernel task\n");
        api->panic("krnl.tat force-terminated by fuck", 0);
        return 1;
    }

    api->print("force-stopping task: ");
    api->print(target);
    api->putchar('\n');
    rc = api->stop_task_force(target);
    if (rc == 0) {
        api->print("force-stopped task: ");
        api->print(target);
        api->putchar('\n');
        return 0;
    }
    api->print("no such task: ");
    api->print(target);
    api->putchar('\n');
    return 1;
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    if (argc < 2) {
        usage(api);
        return 1;
    }
    if (t_streq(argv[1], "task"))
        return do_task(api, argc, argv);
    if (t_streq(argv[1], "rm"))
        return do_remove(api, argc, argv, 2);
    return do_remove(api, argc, argv, 1);
}
