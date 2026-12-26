/* TAT API binary module: descriptor, syscall ordinals and thunk template. */
#include "tat_api.h"
#include "api_module.h"

_Static_assert(sizeof(struct tat_api) == 404u, "update tat_api module table size");
_Static_assert(sizeof(struct tat_api) == 101u * 4u,
               "tat_api table must remain 32-bit fields only");

__attribute__((section(".module_header"), used, aligned(4)))
const struct tat_api_module tat_api_module_image = {
    .header = {
        .magic = TAT_API_MODULE_MAGIC,
        .version = API_MODULE_VERSION,
        .abi = TAT_API_ABI,
        .table_size = (unsigned int)sizeof(struct tat_api),
        .word_count = (unsigned int)(sizeof(struct tat_api) / sizeof(unsigned int)),
        .last_syscall = TAT_SYS_REQUEST_RECOVERY,
        .header_size = (unsigned int)sizeof(struct tat_api_module_header),
        .reserved = 0u,
    },
    .syscalls = {
        TAT_SYS_PRINT, TAT_SYS_PUTCHAR, TAT_SYS_CLEAR, TAT_SYS_GET_CWD,
        TAT_SYS_CHDIR, TAT_SYS_MKDIR, TAT_SYS_SET_HIDDEN, TAT_SYS_REMOVE,
        TAT_SYS_LIST, TAT_SYS_SET_LS_MODE, TAT_SYS_GET_LS_MODE, TAT_SYS_UNLOCK_HIDDEN,
        TAT_SYS_HIDDEN_UNLOCKED, TAT_SYS_EXISTS, TAT_SYS_TICKS, TAT_SYS_HEAP_USED,
        TAT_SYS_HEAP_TOTAL, TAT_SYS_MMAP_COUNT, TAT_SYS_MEMORY_KB, TAT_SYS_CPU_MODE,
        TAT_SYS_CPU_COUNT, TAT_SYS_CORE_ID, TAT_SYS_CURRENT_RING, TAT_SYS_CURRENT_TASK,
        TAT_SYS_PRINT_TASKS, TAT_SYS_SHUTDOWN, TAT_SYS_REBOOT, TAT_SYS_PANIC,
        TAT_SYS_SHELL_EXIT, TAT_SYS_STOP_TASK, TAT_SYS_VERSION, TAT_SYS_GET_SCREEN_INFO,
        TAT_SYS_SET_PIXEL, TAT_SYS_FILL_RECT, TAT_SYS_DRAW_GLYPH, TAT_SYS_SET_COLOR_MODE,
        TAT_SYS_SET_RESOLUTION, TAT_SYS_READ_KEY, TAT_SYS_FRAMEBUFFER_ADDR, TAT_SYS_VIDEO_MODE_COUNT,
        TAT_SYS_VIDEO_MODE_INFO, TAT_SYS_STOP_TASK_FORCE, TAT_SYS_SPAWN_TASK, TAT_SYS_READ_FILE,
        TAT_SYS_WRITE_FILE, TAT_SYS_FILE_SIZE, TAT_SYS_READ_AT, TAT_SYS_ALLOC,
        TAT_SYS_FREE, TAT_SYS_USERS_ADD, TAT_SYS_USERS_DELETE, TAT_SYS_USERS_PASSWD,
        TAT_SYS_USERS_SUDO, TAT_SYS_USERS_LOGOUT, TAT_SYS_IS_ADMIN, TAT_SYS_CURRENT_USER,
        TAT_SYS_LOGIN, TAT_SYS_SUDO_ACTIVE, TAT_SYS_DRIVE_LIST, TAT_SYS_DRIVE_MODIFY,
        TAT_SYS_RUN_TOOL, TAT_SYS_REQUEST_RECOVERY, TAT_SYS_CONSOLE_CURSOR_X, TAT_SYS_CONSOLE_CURSOR_Y,
        TAT_SYS_CONSOLE_COLS, TAT_SYS_CONSOLE_ROWS, TAT_SYS_CONSOLE_GOTOXY, TAT_SYS_SET_CONSOLE_COLOR,
        TAT_SYS_WAIT_KEY, TAT_SYS_RECOVERY_MODE, TAT_SYS_RECOVERY_MENU, TAT_SYS_RESOLVE_PATH,
        TAT_SYS_ENSURE_DIRS, TAT_SYS_IS_DIR, TAT_SYS_COPY_EXACT, TAT_SYS_DIR_CHILD_NAME,
        TAT_SYS_USERS_SUDO_CLEAR, TAT_SYS_SHELL_EXIT_PENDING, TAT_SYS_SHELL_EXIT_CLEAR, TAT_SYS_RTC_READ,
        TAT_SYS_RTC_WRITE, TAT_SYS_USERS_GET,
    },
    .thunk = { 0xB8, 0, 0, 0, 0, 0xCD, 0x80, 0xC3, 0x90, 0x90 },
};

__attribute__((used))
unsigned int api_module_entry(void)
{
    return TAT_API_ABI;
}
