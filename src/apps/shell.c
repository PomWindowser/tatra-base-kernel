/*
 * shell.c - Resident Ring 3 shell image.
 *
 * The shell is a flat .tat image linked at TAT_SHELL_ADDR (0x00050000) and
 * loaded from C:/sys/shell.tat into its own user-accessible window. It keeps
 * its line editor, history and clipboard state in this image and talks to the
 * kernel only through the public TAT API table; no kernel symbol is linked in.
 *
 * Commands are not built into the shell: every name is resolved to a file in
 * the current folder or in C:/norm/tools, with the .tat suffix optional. That
 * keeps the tool set replaceable and matches the way the documentation asks
 * people to add their own programs.
 *
 * Author: PomWindowser, 2026
 */

#include "tat_api.h"

#define HISTORY_MAX 64
#define HISTORY_LINE 192
#define HISTORY_DIR "C:/sys/data"
#define HISTORY_FILE "C:/sys/data/commandsused.txt"
#define HISTORY_FILE_LIMIT 49152u
#define CLIP_MAX 64
#define SHELL_TOOL_LIMIT 0xF000u

static char line[HISTORY_LINE];
static char history[HISTORY_MAX][HISTORY_LINE];
static int history_count;
static int history_loaded;
static int recovery_shell;
static char clipboard[CLIP_MAX][TAT_PATH_MAX];
static int clipboard_count;

static unsigned int s_len(const char *s)
{
    unsigned int n = 0;
    if (!s)
        return 0;
    while (s[n])
        n++;
    return n;
}

static int s_cmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static void s_copy(char *dst, const char *src, unsigned int cap)
{
    unsigned int i = 0;
    if (!dst || !cap)
        return;
    if (!src)
        src = "";
    while (i + 1u < cap && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void s_append(char *dst, unsigned int cap, const char *src)
{
    unsigned int len;
    if (!dst || !cap)
        return;
    if (!src)
        return;
    len = s_len(dst);
    while (len + 1u < cap && *src)
        dst[len++] = *src++;
    dst[len] = '\0';
}

static void join_path(const char *dir, const char *name, char *out,
                      unsigned int cap)
{
    unsigned int len;
    s_copy(out, dir, cap);
    len = s_len(out);
    if (len > 0 && out[len - 1u] != '/')
        s_append(out, cap, "/");
    s_append(out, cap, name);
}

static const char *path_leaf(const char *path)
{
    const char *leaf = path;
    const char *p;
    if (!path)
        return "";
    for (p = path; *p; p++)
        if (*p == '/')
            leaf = p + 1;
    return leaf;
}

static void print_uint(struct tat_api *api, unsigned int value)
{
    char buffer[12];
    int i = 0;
    if (value == 0) {
        api->putchar('0');
        return;
    }
    while (value) {
        buffer[i++] = (char)('0' + value % 10u);
        value /= 10u;
    }
    while (i--)
        api->putchar(buffer[i]);
}

static int read_secret_line(struct tat_api *api, char *out, unsigned int cap,
                            int secret)
{
    unsigned int len = 0;

    if (!out || cap < 2)
        return -1;
    out[0] = '\0';
    for (;;) {
        int key = api->wait_key();
        if (key == TAT_KEY_ESC)
            return -1;
        if (key == '\n' || key == '\r') {
            out[len] = '\0';
            api->putchar('\n');
            return (int)len;
        }
        if (key == 0x08 || key == 0x7F) {
            if (len) {
                len--;
                if (!secret) {
                    api->putchar('\b');
                    api->putchar(' ');
                    api->putchar('\b');
                }
            }
            continue;
        }
        if (key < 0x20 || key > 0x7E)
            continue;
        if (len + 1u >= cap)
            continue;
        out[len++] = (char)key;
        if (!secret)
            api->putchar((char)key);
    }
}

static int history_push(const char *cmd)
{
    int i;

    if (!cmd || !cmd[0])
        return 0;
    if (history_count > 0 && s_cmp(history[history_count - 1], cmd) == 0)
        return 0;
    if (history_count == HISTORY_MAX) {
        for (i = 1; i < HISTORY_MAX; i++)
            s_copy(history[i - 1], history[i], HISTORY_LINE);
        history_count--;
    }
    s_copy(history[history_count], cmd, HISTORY_LINE);
    history_count++;
    return 1;
}

static void history_rewrite(struct tat_api *api)
{
    unsigned int total = 0;
    unsigned int pos = 0;
    unsigned int i;
    char *buf;

    for (i = 0; i < (unsigned int)history_count; i++)
        total += s_len(history[i]) + 1u;
    buf = (char *)api->alloc(total + 1u);
    if (!buf)
        return;
    for (i = 0; i < (unsigned int)history_count; i++) {
        unsigned int len = s_len(history[i]);
        unsigned int k;
        for (k = 0; k < len; k++)
            buf[pos++] = history[i][k];
        buf[pos++] = '\n';
    }
    api->write_file(HISTORY_FILE, buf, pos, 1);
    api->free(buf);
}

static void history_persist(struct tat_api *api, const char *cmd)
{
    unsigned int cmd_len = s_len(cmd);
    unsigned int old_size;
    unsigned int cap;
    unsigned int pos;
    char *buf;
    int got;

    if (!api->exists("C:/"))
        return;
    if (!api->exists(HISTORY_DIR)) {
        if (api->mkdir(HISTORY_DIR, 1) != 0 && !api->exists(HISTORY_DIR))
            return;
    }
    api->set_hidden(HISTORY_DIR, 1);
    old_size = api->file_size(HISTORY_FILE);
    if (old_size > HISTORY_FILE_LIMIT) {
        history_rewrite(api);
        return;
    }
    cap = old_size + cmd_len + 2u;
    buf = (char *)api->alloc(cap);
    if (!buf)
        return;
    got = 0;
    if (old_size > 0) {
        got = api->read_file(HISTORY_FILE, buf, old_size);
        if (got < 0)
            got = 0;
    }
    pos = (unsigned int)got;
    if (pos > 0 && buf[pos - 1u] != '\n')
        buf[pos++] = '\n';
    for (unsigned int i = 0; i < cmd_len; i++)
        buf[pos++] = cmd[i];
    buf[pos++] = '\n';
    if (api->write_file(HISTORY_FILE, buf, pos, 1) == 0)
        api->set_hidden(HISTORY_FILE, 1);
    api->free(buf);
}

static void history_record(struct tat_api *api, const char *cmd)
{
    if (!history_push(cmd))
        return;
    history_persist(api, cmd);
}

static void history_load(struct tat_api *api)
{
    unsigned int size;
    unsigned int cap;
    char *buf;
    int got;
    int i;
    int start = 0;

    if (history_loaded)
        return;
    history_loaded = 1;
    if (!api->exists("C:/"))
        return;
    size = api->file_size(HISTORY_FILE);
    if (size == 0)
        return;
    cap = size;
    if (cap > HISTORY_FILE_LIMIT)
        cap = HISTORY_FILE_LIMIT;
    buf = (char *)api->alloc(cap + 1u);
    if (!buf)
        return;
    got = api->read_file(HISTORY_FILE, buf, cap);
    if (got > 0) {
        buf[got] = '\0';
        for (i = 0; i <= got; i++) {
            if (i == got || buf[i] == '\n' || buf[i] == '\r') {
                int len = i - start;
                if (len > 0 && len < HISTORY_LINE) {
                    char saved = buf[start + len];
                    buf[start + len] = '\0';
                    history_push(buf + start);
                    buf[start + len] = saved;
                }
                start = i + 1;
            }
        }
    }
    api->free(buf);
}

static void prompt(struct tat_api *api, int *x, int *y)
{
    char cwd[TAT_PATH_MAX];

    api->set_console_color(0x0090D0A0u, 0x00000000u);
    if (recovery_shell)
        api->print("recovery ");
    api->print(api->current_user());
    api->putchar('-');
    api->get_cwd(cwd, sizeof(cwd));
    api->print(cwd);
    if (api->is_admin())
        api->print(" [admin]");
    api->print("> ");
    if (x)
        *x = api->console_cursor_x();
    if (y)
        *y = api->console_cursor_y();
    api->set_console_color(0x00D8E0E8u, 0x00000000u);
}

static void redraw_line(struct tat_api *api, int start_x, int start_y,
                        int old_len, int new_len)
{
    int cols = api->console_cols();
    int total = old_len > new_len ? old_len : new_len;
    int i;
    int end;
    int row;
    int col;

    if (cols < 1)
        cols = 1;
    api->console_gotoxy(start_x, start_y);
    for (i = 0; i < new_len; i++)
        api->putchar(line[i]);
    for (; i < total; i++)
        api->putchar(' ');
    end = start_x + new_len;
    row = start_y + end / cols;
    col = end % cols;
    api->console_gotoxy(col, row);
}

static int read_line(struct tat_api *api, int start_x, int start_y)
{
    int len = 0;
    int hist_pos = history_count;

    for (;;) {
        int key = api->wait_key();
        if (key == TAT_KEY_ALT_F1) {
            if (recovery_shell)
                return -1;
            continue;
        }
        if (key == TAT_KEY_UP) {
            if (hist_pos > 0) {
                int old_len = len;
                hist_pos--;
                s_copy(line, history[hist_pos], sizeof(line));
                len = (int)s_len(line);
                redraw_line(api, start_x, start_y, old_len, len);
            }
            continue;
        }
        if (key == TAT_KEY_DOWN) {
            if (hist_pos < history_count) {
                int old_len = len;
                hist_pos++;
                if (hist_pos >= history_count) {
                    line[0] = '\0';
                    len = 0;
                } else {
                    s_copy(line, history[hist_pos], sizeof(line));
                    len = (int)s_len(line);
                }
                redraw_line(api, start_x, start_y, old_len, len);
            }
            continue;
        }
        if (key == '\n' || key == '\r') {
            api->putchar('\n');
            line[len] = '\0';
            return len;
        }
        if (key == 0x08 || key == 0x7F) {
            if (len > 0) {
                len--;
                hist_pos = history_count;
                api->putchar('\b');
            }
            continue;
        }
        if (key >= 32 && key < 127 && len < (int)sizeof(line) - 1) {
            line[len++] = (char)key;
            hist_pos = history_count;
            api->putchar((char)key);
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

static int run_file(struct tat_api *api, const char *path, int argc,
                    char **argv)
{
    unsigned int size = api->file_size(path);
    const char *args[TAT_MAX_ARGS];
    int count;
    int i;

    if (size == 0 || size >= SHELL_TOOL_LIMIT) {
        api->print(path);
        api->print(" is not a runnable .tat (");
        print_uint(api, size);
        api->print(" bytes)\n");
        return -1;
    }
    count = argc < TAT_MAX_ARGS ? argc : TAT_MAX_ARGS;
    if (count < 0)
        count = 0;
    for (i = 0; i < count; i++)
        args[i] = (argv && argv[i]) ? argv[i] : "";
    return api->run_tool(path, count, args);
}

static int resolve_command_path(struct tat_api *api, const char *name,
                                char *out, unsigned int cap)
{
    char bare[160];
    char with_ext[160];
    char tools[160];
    char tools_ext[160];
    const char *paths[4];
    int i;

    s_copy(bare, name, sizeof(bare));
    s_copy(with_ext, name, sizeof(with_ext));
    s_append(with_ext, sizeof(with_ext), ".tat");
    s_copy(tools, "C:/norm/tools/", sizeof(tools));
    s_append(tools, sizeof(tools), name);
    s_copy(tools_ext, "C:/norm/tools/", sizeof(tools_ext));
    s_append(tools_ext, sizeof(tools_ext), name);
    s_append(tools_ext, sizeof(tools_ext), ".tat");
    paths[0] = bare;
    paths[1] = with_ext;
    paths[2] = tools;
    paths[3] = tools_ext;
    for (i = 0; i < 4; i++) {
        if (api->file_size(paths[i]) > 0) {
            s_copy(out, paths[i], cap);
            return 0;
        }
    }
    return -1;
}

static int clipboard_add(struct tat_api *api, const char *path)
{
    int i;
    char resolved[TAT_PATH_MAX];

    if (api->resolve_path(path, resolved, sizeof(resolved)) != 0)
        return -1;
    for (i = 0; i < clipboard_count; i++)
        if (s_cmp(clipboard[i], resolved) == 0)
            return 0;
    if (clipboard_count >= CLIP_MAX)
        return -1;
    s_copy(clipboard[clipboard_count++], resolved, TAT_PATH_MAX);
    return 0;
}

static int shell_copy(struct tat_api *api, int argc, char **argv)
{
    char src[TAT_PATH_MAX];

    if (!api->exists("C:/")) {
        api->print("copy: filesystem is not mounted\n");
        return 1;
    }
    if (argc < 2) {
        api->print("usage: copy <src> [dst] | copy -a [dst]\n");
        return 1;
    }
    if (s_cmp(argv[1], "-a") == 0) {
        char cwd[TAT_PATH_MAX];
        char dst[TAT_PATH_MAX];
        unsigned int count = 0;
        unsigned int failed = 0;

        api->get_cwd(cwd, sizeof(cwd));
        if (!api->is_dir(cwd)) {
            api->print("copy: cannot read current folder\n");
            return 1;
        }
        if (argc >= 3) {
            if (api->resolve_path(argv[2], dst, sizeof(dst)) != 0 ||
                api->ensure_dirs(dst) != 0) {
                api->print("copy: cannot create destination folder\n");
                return 1;
            }
            for (unsigned int index = 0;; index++) {
                char name[TAT_PATH_MAX];
                char from[TAT_PATH_MAX];
                char to[TAT_PATH_MAX];
                int got = api->dir_child_name(cwd, index,
                                              recovery_shell ? 1 : 0,
                                              name, sizeof(name));
                if (got <= 0)
                    break;
                join_path(cwd, name, from, sizeof(from));
                join_path(dst, name, to, sizeof(to));
                if (api->copy_exact(from, to, 1) != 0)
                    failed++;
                else
                    count++;
            }
            api->print("copied ");
            print_uint(api, count);
            api->print(" item");
            api->print(count == 1 ? "" : "s");
            if (failed)
                api->print(" (some failed)");
            api->putchar('\n');
            return failed ? 1 : 0;
        }
        clipboard_count = 0;
        for (unsigned int index = 0;; index++) {
            char name[TAT_PATH_MAX];
            char full[TAT_PATH_MAX];
            int got = api->dir_child_name(cwd, index,
                                          recovery_shell ? 1 : 0,
                                          name, sizeof(name));
            if (got <= 0)
                break;
            join_path(cwd, name, full, sizeof(full));
            if (clipboard_add(api, full) != 0)
                failed++;
            else
                count++;
        }
        if (failed) {
            api->print("copy: clipboard is full\n");
            return 1;
        }
        print_uint(api, count);
        api->print(" item");
        api->print(count == 1 ? "" : "s");
        api->print(" copied to clipboard\n");
        return 0;
    }

    if (api->resolve_path(argv[1], src, sizeof(src)) != 0) {
        api->print("copy: invalid source path\n");
        return 1;
    }
    if (!api->exists(src)) {
        api->print("copy: ");
        api->print(argv[1]);
        api->print(" not found\n");
        return 1;
    }
    if (argc >= 3) {
        char dst[TAT_PATH_MAX];
        char target[TAT_PATH_MAX];

        if (api->resolve_path(argv[2], dst, sizeof(dst)) != 0) {
            api->print("copy: invalid destination path\n");
            return 1;
        }
        if (api->is_dir(dst))
            join_path(dst, path_leaf(src), target, sizeof(target));
        else
            s_copy(target, dst, sizeof(target));
        if (api->copy_exact(src, target, 1) != 0) {
            api->print("copy: failed\n");
            return 1;
        }
        api->print("copied ");
        api->print(src);
        api->print(" to ");
        api->print(target);
        api->putchar('\n');
        return 0;
    }

    clipboard_count = 0;
    if (clipboard_add(api, src) != 0) {
        api->print("copy: clipboard is full\n");
        return 1;
    }
    api->print("copied to clipboard: ");
    api->print(src);
    api->putchar('\n');
    return 0;
}

static int shell_paste(struct tat_api *api, int argc, char **argv)
{
    char cwd[TAT_PATH_MAX];
    char names[192];
    unsigned int used = 0;
    int conflicts = 0;
    int overwrite = 1;
    unsigned int copied = 0;
    unsigned int skipped = 0;
    unsigned int failed = 0;

    (void)argc;
    (void)argv;
    if (!api->exists("C:/")) {
        api->print("paste: filesystem is not mounted\n");
        return 1;
    }
    if (clipboard_count <= 0) {
        api->print("paste: clipboard is empty\n");
        return 1;
    }
    api->get_cwd(cwd, sizeof(cwd));
    names[0] = '\0';
    for (int i = 0; i < clipboard_count; i++) {
        char dest[TAT_PATH_MAX];
        const char *leaf = path_leaf(clipboard[i]);
        join_path(cwd, leaf, dest, sizeof(dest));
        if (!api->exists(dest))
            continue;
        if (conflicts > 0 && used + 2u < sizeof(names)) {
            names[used++] = ',';
            names[used++] = ' ';
        }
        for (unsigned int k = 0; leaf[k] && used + 1u < sizeof(names); k++)
            names[used++] = leaf[k];
        names[used] = '\0';
        conflicts++;
    }
    if (conflicts > 0) {
        api->print("Do you want to overwrite existing files that already exist {");
        api->print(names);
        api->print("}? [Y/N] ");
        for (;;) {
            int key = api->wait_key();
            if (key == 'y' || key == 'Y') {
                overwrite = 1;
                api->putchar((char)key);
                api->putchar('\n');
                break;
            }
            if (key == 'n' || key == 'N') {
                overwrite = 0;
                api->putchar((char)key);
                api->putchar('\n');
                break;
            }
        }
    }
    for (int i = 0; i < clipboard_count; i++) {
        char dest[TAT_PATH_MAX];
        const char *leaf = path_leaf(clipboard[i]);
        int exists;
        join_path(cwd, leaf, dest, sizeof(dest));
        exists = api->exists(dest);
        if (exists && !overwrite) {
            skipped++;
            continue;
        }
        if (api->copy_exact(clipboard[i], dest, overwrite ? 1 : 0) != 0)
            failed++;
        else
            copied++;
    }
    api->print("pasted ");
    print_uint(api, copied);
    api->print(" item");
    api->print(copied == 1 ? "" : "s");
    if (skipped)
        api->print(" (skipped existing)");
    if (failed)
        api->print(" (some failed)");
    api->putchar('\n');
    return failed ? 1 : 0;
}

static int shell_login(struct tat_api *api, int argc, char **argv)
{
    char name[20];
    char password[64];

    if (argc >= 2)
        s_copy(name, argv[1], sizeof(name));
    else {
        api->print("Username: ");
        if (read_secret_line(api, name, sizeof(name), 0) < 0)
            return 1;
    }
    api->print("Password: ");
    if (read_secret_line(api, password, sizeof(password), 1) < 0) {
        api->print("Login cancelled.\n");
        return 1;
    }
    if (api->login(name, password) == 0) {
        api->print("Signed in as ");
        api->print(api->current_user());
        if (api->is_admin())
            api->print(" (administrator)");
        api->putchar('\n');
        return 0;
    }
    api->print("Login failed.\n");
    return 1;
}

static int shell_logout(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    api->users_logout();
    api->users_sudo_clear();
    api->print("Logged out; guest session active.\n");
    return 0;
}

static int run_command(struct tat_api *api, int argc, char **argv);

static int shell_sudo(struct tat_api *api, int argc, char **argv)
{
    char path[TAT_PATH_MAX];
    char *sudo_argv[2];
    int rc;

    if (argc < 2) {
        api->print("usage: sudo <command> [args...]\n");
        return 1;
    }
    if (s_cmp(argv[1], "sudo") == 0) {
        api->print("sudo: cannot nest sudo\n");
        return 1;
    }
    if (resolve_command_path(api, "sudo", path, sizeof(path)) != 0) {
        api->print("sudo: sudo.tat is missing\n");
        return 1;
    }
    sudo_argv[0] = "sudo";
    sudo_argv[1] = 0;
    rc = run_file(api, path, 1, sudo_argv);
    if (rc != 0)
        return rc > 0 ? rc : 1;
    rc = run_command(api, argc - 1, argv + 1);
    api->users_sudo_clear();
    return rc;
}

static int is_drive_token(const char *text)
{
    char c;
    if (!text || !text[0] || text[1] != ':' ||
        (text[2] != '\0' && !(text[2] == '/' && text[3] == '\0')))
        return 0;
    c = text[0];
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int run_command(struct tat_api *api, int argc, char **argv)
{
    char path[TAT_PATH_MAX];
    const char *name = argv[0];

    if (s_cmp(name, "copy") == 0)
        return shell_copy(api, argc, argv);
    if (s_cmp(name, "paste") == 0)
        return shell_paste(api, argc, argv);
    if (s_cmp(name, "cd") == 0) {
        if (argc < 2) {
            char cwd[TAT_PATH_MAX];
            api->get_cwd(cwd, sizeof(cwd));
            api->print(cwd);
            api->putchar('\n');
            return 0;
        }
        if (api->chdir(argv[1]) != 0) {
            api->print("cd: no such directory: ");
            api->print(argv[1]);
            api->putchar('\n');
            return 1;
        }
        return 0;
    }
    if (is_drive_token(name)) {
        if (api->chdir(name) != 0) {
            api->print(name);
            api->print(" is not an available drive\n");
            return 1;
        }
        return 0;
    }
    if (s_cmp(name, "login") == 0)
        return shell_login(api, argc, argv);
    if (s_cmp(name, "logout") == 0)
        return shell_logout(api, argc, argv);
    if (s_cmp(name, "sudo") == 0)
        return shell_sudo(api, argc, argv);

    if (resolve_command_path(api, name, path, sizeof(path)) != 0) {
        api->print("unknown command: ");
        api->print(name);
        api->print(" (try help)\n");
        return -1;
    }
    return run_file(api, path, argc, argv);
}

static void shell_loop(struct tat_api *api)
{
    for (;;) {
        int start_x = 0;
        int start_y = 0;
        int rc;
        int nread;
        char raw[sizeof(line)];
        char *argv[TAT_MAX_ARGS];
        int argc;

        prompt(api, &start_x, &start_y);
        nread = read_line(api, start_x, start_y);
        if (nread < 0) {
            if (recovery_shell) {
                api->print("Returning to the recovery menu.\n");
                if (api->recovery_menu() != 0) {
                    recovery_shell = 0;
                    api->print("Leaving the recovery shell.\n");
                }
                api->clear();
            }
            continue;
        }
        if (nread == 0)
            continue;
        s_copy(raw, line, sizeof(raw));
        argc = tokenize(line, argv);
        if (argc == 0)
            continue;
        history_record(api, raw);
        rc = run_command(api, argc, argv);
        if (rc > 0) {
            api->print("(exit status ");
            print_uint(api, (unsigned int)rc);
            api->print(")\n");
        }
        if (api->shell_exit_pending()) {
            api->shell_exit_clear();
            if (recovery_shell) {
                api->print("Leaving the recovery shell.\n");
                if (api->recovery_menu() != 0)
                    recovery_shell = 0;
                api->clear();
                continue;
            }
            api->print("Shell closed. Press any key to reopen it.\n");
            api->wait_key();
            api->clear();
        }
    }
}

static void shell_main(struct tat_api *api)
{
    recovery_shell = api->recovery_mode() ? 1 : 0;
    history_load(api);
    if (recovery_shell)
        api->print("Recovery shell: hidden folders are visible and unlocked.\n");
    shell_loop(api);
}

__attribute__((section(".text.boot"), used)) int _start(void)
{
    struct tat_api *api = tat_api();
    if (!api || api->abi != TAT_API_ABI || api->size < sizeof(struct tat_api)) {
        if (api && api->print &&
            api->size >= __builtin_offsetof(struct tat_api, print) +
                              sizeof(api->print))
            api->print("shell: incompatible TAT API\n");
        return 1;
    }
    shell_main(api);
    return 0;
}
