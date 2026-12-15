/*
 * shell.c - Line editor, command lookup and .tat loading.
 *
 * Commands are not built into the shell: every name is resolved to a file in
 * the current folder or in C:/norm/tools, with the .tat suffix optional. That
 * keeps the tool set replaceable and matches the way the documentation asks
 * people to add their own programs.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

static char line[192];
static int recovery_shell;

static const char *cwd_for_prompt(void);

static void prompt(void)
{
    console_set_color(0x0090D0A0u, 0x00000000u);
    console_printf("%s%s> ", recovery_shell ? "recovery " : "", cwd_for_prompt());
    console_set_color(0x00D8E0E8u, 0x00000000u);
}

static const char *cwd_for_prompt(void)
{
    static char cwd[TAT_PATH_MAX];
    vfs_getcwd(cwd, sizeof(cwd));
    return cwd;
}

static int read_line(void)
{
    int len = 0;
    for (;;) {
        int key = kbd_wait();
        if (key == KEY_ALT_F1) {
            if (recovery_shell)
                return -1;
            continue;
        }
        if (key == '\n' || key == '\r') {
            console_putc('\n');
            line[len] = '\0';
            return len;
        }
        if (key == 0x08 || key == 0x7F) {
            if (len > 0) {
                len--;
                console_putc('\b');
            }
            continue;
        }
        if (key >= 32 && key < 127 && len < (int)sizeof(line) - 1) {
            line[len++] = (char)key;
            console_putc((char)key);
        }
    }
}

static int tokenize(char *text, char **argv)
{
    int argc = 0;
    int i = 0;
    while (text[i] && argc < TAT_MAX_ARGS) {
        while (text[i] == ' ' || text[i] == '\t')
            i++;
        if (!text[i])
            break;
        argv[argc++] = &text[i];
        while (text[i] && text[i] != ' ' && text[i] != '\t')
            i++;
        if (text[i])
            text[i++] = '\0';
    }
    return argc;
}

static int run_file(const char *path, int argc, char **argv)
{
    u32 size = vfs_file_size(path);
    int rc;
    int (*entry)(void);

    if (size == 0 || size >= 0xF000u) {
        console_printf("%s is not a runnable .tat (%u bytes)\n", path, size);
        return -1;
    }
    kmemset((void *)TOOL_ADDR, 0, TOOL_WINDOW);
    if (vfs_read_file(path, (void *)TOOL_ADDR, 0xF000u) <= 0) {
        console_printf("cannot load %s\n", path);
        return -1;
    }
    api_set_args(argc, argv);
    entry = (int (*)(void))TOOL_ADDR;
    rc = entry();
    return rc;
}

static int run_command(int argc, char **argv)
{
    char bare[160];
    char with_ext[160];
    char tools[160];
    char tools_ext[160];
    const char *name = argv[0];
    const char *paths[4];
    int i;

    ksnprintf(bare, sizeof(bare), "%s", name);
    ksnprintf(with_ext, sizeof(with_ext), "%s.tat", name);
    ksnprintf(tools, sizeof(tools), "C:/norm/tools/%s", name);
    ksnprintf(tools_ext, sizeof(tools_ext), "C:/norm/tools/%s.tat", name);
    paths[0] = bare;
    paths[1] = with_ext;
    paths[2] = tools;
    paths[3] = tools_ext;

    for (i = 0; i < 4; i++) {
        if (vfs_file_size(paths[i]) > 0)
            return run_file(paths[i], argc, argv);
    }
    console_printf("unknown command: %s (try help)\n", name);
    return -1;
}

static void shell_loop(void)
{
    for (;;) {
        prompt();
        int nread = read_line();
        if (nread < 0) {
            if (recovery_shell) {
                console_puts("Returning to the recovery menu.\n");
                return;
            }
            continue;
        }
        if (nread == 0)
            continue;
        char *argv[TAT_MAX_ARGS];
        int argc = tokenize(line, argv);
        if (argc == 0)
            continue;
        int rc = run_command(argc, argv);
        if (!sched_current_alive()) {
            for (;;)
                __asm__ volatile("sti; hlt");
        }
        if (rc > 0)
            console_printf("(exit status %d)\n", rc);
        if (sched_shell_exit()) {
            sched_set_shell_exit(0);
            if (recovery_shell) {
                console_puts("Leaving the recovery shell.\n");
                return;
            }
            console_puts("Shell closed. Press any key to reopen it.\n");
            kbd_wait();
            console_clear();
        }
    }
}

void shell_main(void)
{
    recovery_shell = 0;
    shell_loop();
}

void shell_recovery(void)
{
    recovery_shell = 1;
    console_puts("Recovery shell: hidden folders are visible and unlocked.\n");
    shell_loop();
    recovery_shell = 0;
}

void shell_set_recovery(int on)
{
    recovery_shell = on ? 1 : 0;
}

int shell_running(void)
{
    return 1;
}
