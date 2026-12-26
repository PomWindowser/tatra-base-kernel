/*
 * tat_api.h - Runtime contract for Ring 3 applications in C:/norm/tools.
 *
 * Tools are flat, position-dependent binaries linked at 0x00080000 and run at
 * CPL 3. The table at TAT_API_ADDR is a read-only dispatch object: every field
 * is a tiny user-mode thunk that puts a syscall number in EAX and executes
 * `int 0x80`. The kernel validates every user pointer before touching it.
 *
 * Author: PomWindowser, 2026
 */
#ifndef TAT_API_H
#define TAT_API_H

#define TAT_API_ABI    12u /* New fields are only ever appended */
#define TAT_API_ADDR   0x00090000u
#define TAT_THUNK_ADDR 0x00090800u
#define TAT_MAX_ARGS   16
#define TAT_USER_MAX   32
#define TAT_PATH_MAX   128

/* User-mode memory layout. The kernel keeps everything below 0x10000
 * supervisor-only; the user heap, stack, image windows and API page are
 * mapped user-accessible in the low 4 MiB page table.
 *
 * 0x10000..0x50000  temporary user heap for tools and forms
 * 0x50000..0x60000  resident Ring 3 shell image (loaded at boot)
 * 0x67000..0x6F000  separate user stacks: tools below, shell at the top
 * 0x70000..0x80000  display driver window (Ring 0)
 * 0x80000..0x90000  .tat tool window (one tool at a time)
 * 0x90000..0xA0000  API table, thunks, argv and string return slots */
#define TAT_USER_BASE        0x00010000u
#define TAT_USER_LIMIT       0x000A0000u
#define TAT_USER_HEAP_LIMIT  0x00050000u
#define TAT_SHELL_ADDR       0x00050000u
#define TAT_SHELL_WINDOW     0x00010000u
#define TAT_SHELL_STACK      0x0006F000u
#define TAT_TOOL_STACK       0x00067000u
#define TAT_USER_STACK       TAT_SHELL_STACK
#define TAT_USER_RETURN 0x00090F00u

/* Keyboard values returned by read_key()/wait_key() beyond ASCII. */
#define TAT_KEY_UP     0x100
#define TAT_KEY_DOWN   0x101
#define TAT_KEY_ALT_F1 0x102
#define TAT_KEY_ESC    0x1B

/* Hidden entries are properties of folders. These flags are shared by the
 * ls and rm tools so the shell and the tools agree on one meaning. */
#define TAT_LS_HIDDEN   0x01u
#define TAT_LS_VISIBLE  0x02u
#define TAT_RM_FORCE    0x01u
#define TAT_RM_ALL      0x02u
#define TAT_RM_HIDDEN   0x04u
#define TAT_RM_VISIBLE  0x08u
#define TAT_LS_MODE_VISIBLE 0u
#define TAT_LS_MODE_HIDDEN  1u
#define TAT_LS_MODE_BOTH    2u

/* Color mode identifiers for set_color_mode() */
#define TAT_COLOR_NORMAL     0u
#define TAT_COLOR_MONOCHROME 1u
#define TAT_COLOR_AMBER      2u
#define TAT_COLOR_GREEN      3u
#define TAT_COLOR_16         4u

/* Drive flags returned by drive_list(). */
#define TAT_DRIVE_HIDDEN   0x01u
#define TAT_DRIVE_LOCKED   0x02u
#define TAT_DRIVE_CRITICAL 0x04u
#define TAT_DRIVE_SYSTEM   0x08u
#define TAT_DRIVE_RECOVERY 0x10u
#define TAT_DRIVE_REMOVABLE 0x20u

/* Operations accepted by drive_modify(). */
#define TAT_DRIVE_UNHIDE 1
#define TAT_DRIVE_HIDE   2
#define TAT_DRIVE_WIPE   3

struct tat_drive_info {
    char letter;
    char kind[16];
    char label[32];
    unsigned int sectors;
    unsigned int flags;
    unsigned int partition_lba;
};

/* Syscall numbers. The thunk written into each table entry encodes one of
 * these values. Argument order is the C prototype order; the dispatcher reads
 * arguments from the caller's stack after the return address. */
enum tat_syscall {
    TAT_SYS_PRINT = 1,
    TAT_SYS_PUTCHAR,
    TAT_SYS_CLEAR,
    TAT_SYS_GET_CWD,
    TAT_SYS_CHDIR,
    TAT_SYS_MKDIR,
    TAT_SYS_SET_HIDDEN,
    TAT_SYS_REMOVE,
    TAT_SYS_LIST,
    TAT_SYS_SET_LS_MODE,
    TAT_SYS_GET_LS_MODE,
    TAT_SYS_UNLOCK_HIDDEN,
    TAT_SYS_HIDDEN_UNLOCKED,
    TAT_SYS_EXISTS,
    TAT_SYS_TICKS,
    TAT_SYS_HEAP_USED,
    TAT_SYS_HEAP_TOTAL,
    TAT_SYS_MMAP_COUNT,
    TAT_SYS_MEMORY_KB,
    TAT_SYS_CPU_MODE,
    TAT_SYS_CPU_COUNT,
    TAT_SYS_CORE_ID,
    TAT_SYS_CURRENT_RING,
    TAT_SYS_CURRENT_TASK,
    TAT_SYS_PRINT_TASKS,
    TAT_SYS_SHUTDOWN,
    TAT_SYS_REBOOT,
    TAT_SYS_PANIC,
    TAT_SYS_SHELL_EXIT,
    TAT_SYS_STOP_TASK,
    TAT_SYS_VERSION,
    TAT_SYS_GET_SCREEN_INFO,
    TAT_SYS_SET_PIXEL,
    TAT_SYS_FILL_RECT,
    TAT_SYS_DRAW_GLYPH,
    TAT_SYS_SET_COLOR_MODE,
    TAT_SYS_SET_RESOLUTION,
    TAT_SYS_READ_KEY,
    TAT_SYS_FRAMEBUFFER_ADDR,
    TAT_SYS_VIDEO_MODE_COUNT,
    TAT_SYS_VIDEO_MODE_INFO,
    TAT_SYS_STOP_TASK_FORCE,
    TAT_SYS_SPAWN_TASK,
    TAT_SYS_READ_FILE,
    TAT_SYS_WRITE_FILE,
    TAT_SYS_FILE_SIZE,
    TAT_SYS_READ_AT,
    TAT_SYS_ALLOC,
    TAT_SYS_FREE,
    TAT_SYS_USERS_ADD,
    TAT_SYS_USERS_DELETE,
    TAT_SYS_USERS_PASSWD,
    TAT_SYS_USERS_SUDO,
    TAT_SYS_USERS_LOGOUT,
    TAT_SYS_IS_ADMIN,
    TAT_SYS_CURRENT_USER,
    TAT_SYS_LOGIN,
    TAT_SYS_SUDO_ACTIVE,
    TAT_SYS_DRIVE_LIST,
    TAT_SYS_DRIVE_MODIFY,
    TAT_SYS_RUN_TOOL,
    /* Ring 3 shell services (ABI 11). */
    TAT_SYS_CONSOLE_CURSOR_X,
    TAT_SYS_CONSOLE_CURSOR_Y,
    TAT_SYS_CONSOLE_COLS,
    TAT_SYS_CONSOLE_ROWS,
    TAT_SYS_CONSOLE_GOTOXY,
    TAT_SYS_SET_CONSOLE_COLOR,
    TAT_SYS_WAIT_KEY,
    TAT_SYS_RECOVERY_MODE,
    TAT_SYS_RECOVERY_MENU,
    TAT_SYS_RESOLVE_PATH,
    TAT_SYS_ENSURE_DIRS,
    TAT_SYS_IS_DIR,
    TAT_SYS_COPY_EXACT,
    TAT_SYS_DIR_CHILD_NAME,
    TAT_SYS_USERS_SUDO_CLEAR,
    TAT_SYS_SHELL_EXIT_PENDING,
    TAT_SYS_SHELL_EXIT_CLEAR,
    TAT_SYS_RTC_READ,
    TAT_SYS_RTC_WRITE,
    TAT_SYS_USERS_GET,
    TAT_SYS_TOOL_EXIT = 250,
    TAT_SYS_REQUEST_RECOVERY = 251
};

struct tat_rtc_time {
    unsigned int year;
    unsigned int month;
    unsigned int day;
    unsigned int hour;
    unsigned int minute;
    unsigned int second;
};

struct tat_api {
    unsigned int abi;
    unsigned int size;

    /* Console and shell state. */
    void (*print)(const char *text);
    void (*putchar)(char c);
    void (*clear)(void);
    char *argv[TAT_MAX_ARGS];
    int argc;
    void (*get_cwd)(char *out, unsigned int cap);

    /* Virtual filesystem. Paths may be absolute ("C:/sys", "R:/boot") or
     * relative to the invoking shell. Each call returns 0 on success, -1 on
     * error, -2 when administrative (sudo) authority is required. */
    int (*chdir)(const char *path);
    int (*mkdir)(const char *path, int hidden);
    int (*set_hidden)(const char *path, int hidden);
    int (*remove)(const char *path, unsigned int flags);
    int (*list)(const char *path, unsigned int flags);
    void (*set_ls_mode)(unsigned int mode);
    unsigned int (*get_ls_mode)(void);
    void (*unlock_hidden)(int unlock);
    int (*hidden_unlocked)(void);
    int (*exists)(const char *path);

    /* Instrumentation. */
    unsigned int (*ticks)(void);
    unsigned int (*heap_used)(void);
    unsigned int (*heap_total)(void);
    unsigned int (*mmap_count)(void);
    unsigned int (*memory_kb)(void);
    const char *(*cpu_mode)(void);
    unsigned int (*cpu_count)(void);
    unsigned int (*core_id)(void);
    unsigned int (*current_ring)(void);
    const char *(*current_task)(void);
    void (*print_tasks)(void);

    /* Power and failure paths. */
    void (*shutdown)(void);
    void (*reboot)(void);
    void (*panic)(const char *reason, int recoverable);
    void (*shell_exit)(void);
    int (*stop_task)(const char *name);
    const char *(*version)(void);

    /* Graphics and display. */
    int (*get_screen_info)(unsigned int *width, unsigned int *height,
                           unsigned int *bpp, unsigned int *pitch);
    void (*set_pixel)(unsigned int x, unsigned int y, unsigned int color);
    void (*fill_rect)(unsigned int x, unsigned int y,
                      unsigned int w, unsigned int h, unsigned int color);
    int (*draw_glyph)(unsigned int x, unsigned int y, char c,
                      unsigned int fg, unsigned int bg);
    int (*set_color_mode)(unsigned int mode);
    int (*set_resolution)(unsigned int width, unsigned int height, unsigned int bpp);
    unsigned int (*read_key)(void);

    /* Display geometry additions. */
    unsigned int (*framebuffer_addr)(void);
    int (*video_mode_count)(void);
    int (*video_mode_info)(unsigned int index, unsigned int *width,
                           unsigned int *height, unsigned int *bpp);

    /* Task control additions. */
    int (*stop_task_force)(const char *name);
    int (*spawn_task)(const char *path, char *name_out, unsigned int name_cap);

    /* File content additions. */
    int (*read_file)(const char *path, void *buffer, unsigned int cap);
    int (*write_file)(const char *path, const void *data, unsigned int size,
                      int hidden);

    /* Streaming file access and temporary user memory. */
    unsigned int (*file_size)(const char *path);
    int (*read_at)(const char *path, unsigned int offset,
                   void *buffer, unsigned int cap);
    void *(*alloc)(unsigned int size);
    void (*free)(void *ptr);

    /* Accounts, sudo and multi-drive management. */
    int (*users_add)(const char *name, const char *password, int admin);
    int (*users_delete)(const char *name);
    int (*users_passwd)(const char *name, const char *old_password,
                        const char *new_password);
    int (*users_sudo)(const char *password);
    void (*users_logout)(void);
    int (*is_admin)(void);
    const char *(*current_user)(void);
    int (*login)(const char *name, const char *password);
    int (*sudo_active)(void);
    int (*drive_list)(struct tat_drive_info *out, unsigned int max);
    int (*drive_modify)(const char *letter, int operation, const char *confirm);
    /* Starts another tool by name or path ("useradd", "C:/norm/tools/ls.tat")
     * and returns its exit code. The account aliases forward through this. */
    int (*run_tool)(const char *path, int argc, const char *const *argv);
    void (*request_recovery)(void);

    /* Ring 3 shell support additions (ABI 11). */
    int (*console_cursor_x)(void);
    int (*console_cursor_y)(void);
    int (*console_cols)(void);
    int (*console_rows)(void);
    void (*console_gotoxy)(int x, int y);
    void (*set_console_color)(unsigned int fg, unsigned int bg);
    int (*wait_key)(void);
    int (*recovery_mode)(void);
    int (*recovery_menu)(void);
    int (*resolve_path)(const char *path, char *out, unsigned int cap);
    int (*ensure_dirs)(const char *path);
    int (*is_dir)(const char *path);
    int (*copy_exact)(const char *src, const char *dst, int overwrite);
    int (*dir_child_name)(const char *path, unsigned int index,
                          int include_hidden, char *out, unsigned int cap);
    void (*users_sudo_clear)(void);
    int (*shell_exit_pending)(void);
    void (*shell_exit_clear)(void);
    int (*rtc_read)(struct tat_rtc_time *out);
    int (*rtc_write)(const struct tat_rtc_time *in);
    int (*users_get)(unsigned int index, char *name, unsigned int cap,
                     int *admin);
};

static inline struct tat_api *tat_api(void)
{
    return (struct tat_api *)TAT_API_ADDR;
}

#endif /* TAT_API_H */
