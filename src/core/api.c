/*
 * api.c - Fills the fixed table that every .tat tool sees at 0x00090000.
 *
 * The table is a plain struct in low memory, not a syscall gate: tools already
 * run in kernel space, and the fixed address keeps their binaries free of
 * relocations against kernel symbols.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"
#include "tat_api.h"

static void api_print(const char *text)
{
    console_puts(text ? text : "");
}

static void api_putchar(char c)
{
    console_putc(c);
}

static void api_clear(void)
{
    console_clear();
}

static void api_get_cwd(char *out, unsigned int cap)
{
    vfs_getcwd(out, cap);
}

static int api_chdir(const char *path)
{
    return vfs_chdir(path);
}

static int api_mkdir(const char *path, int hidden)
{
    return vfs_mkdir(path, hidden);
}

static int api_set_hidden(const char *path, int hidden)
{
    return vfs_set_hidden(path, hidden);
}

static int api_remove(const char *path, unsigned int flags)
{
    return vfs_remove(path, flags);
}

static int api_list(const char *path, unsigned int flags)
{
    return vfs_list(path, flags);
}

static void api_set_ls_mode(unsigned int mode)
{
    vfs_set_ls_mode(mode);
}

static unsigned int api_get_ls_mode(void)
{
    return vfs_get_ls_mode();
}

static void api_unlock_hidden(int unlock)
{
    vfs_set_hidden_unlocked(unlock);
}

static int api_hidden_unlocked(void)
{
    return (int)vfs_hidden_unlocked();
}

static int api_exists(const char *path)
{
    return vfs_exists(path);
}

static unsigned int api_ticks(void)
{
    return timer_ticks();
}

static unsigned int api_heap_used(void)
{
    return heap_used();
}

static unsigned int api_heap_total(void)
{
    return heap_total();
}

static unsigned int api_mmap_count(void)
{
    return boot_mmap_count();
}

static unsigned int api_memory_kb(void)
{
    return boot_memory_kb();
}

static const char *api_cpu_mode(void)
{
    return cpu_mode();
}

static unsigned int api_cpu_count(void)
{
    return smp_cpu_count();
}

static unsigned int api_core_id(void)
{
    return smp_core_id();
}

static unsigned int api_ring(void)
{
    return sched_current_ring();
}

static const char *api_task(void)
{
    return sched_current_name();
}

static void api_print_tasks(void)
{
    sched_print_tasks();
}

static void api_shutdown(void)
{
    power_shutdown();
}

static void api_reboot(void)
{
    power_reboot();
}

static void api_panic(const char *reason, int recoverable)
{
    kernel_panic(reason ? reason : "requested by application", recoverable);
}

static void api_shell_exit(void)
{
    sched_set_shell_exit(1);
}

static int api_stop_task(const char *name)
{
    return sched_task_stop(name);
}

static int api_stop_task_force(const char *name)
{
    return sched_task_stop_force(name);
}

static int api_spawn_task(const char *path, char *name_out,
                          unsigned int name_cap)
{
    return sched_spawn_task(path, name_out, name_cap);
}

static const char *api_version(void)
{
    return KERNEL_VERSION;
}

void api_init(void)
{
    struct tat_api *api = (struct tat_api *)TAT_API_ADDR;

    kmemset(api, 0, sizeof(*api));
    api->abi = TAT_API_ABI;
    api->size = sizeof(*api);

    /* Console and shell */
    api->print = api_print;
    api->putchar = api_putchar;
    api->clear = api_clear;
    api->get_cwd = api_get_cwd;

    /* Virtual filesystem */
    api->chdir = api_chdir;
    api->mkdir = api_mkdir;
    api->set_hidden = api_set_hidden;
    api->remove = api_remove;
    api->list = api_list;
    api->set_ls_mode = api_set_ls_mode;
    api->get_ls_mode = api_get_ls_mode;
    api->unlock_hidden = api_unlock_hidden;
    api->hidden_unlocked = api_hidden_unlocked;
    api->exists = api_exists;

    /* Instrumentation */
    api->ticks = api_ticks;
    api->heap_used = api_heap_used;
    api->heap_total = api_heap_total;
    api->mmap_count = api_mmap_count;
    api->memory_kb = api_memory_kb;
    api->cpu_mode = api_cpu_mode;
    api->cpu_count = api_cpu_count;
    api->core_id = api_core_id;
    api->current_ring = api_ring;
    api->current_task = api_task;
    api->print_tasks = api_print_tasks;

    /* Power, task control and version */
    api->shutdown = api_shutdown;
    api->reboot = api_reboot;
    api->panic = api_panic;
    api->shell_exit = api_shell_exit;
    api->stop_task = api_stop_task;
    api->version = api_version;

    api->get_screen_info = api_get_screen_info;
    api->set_pixel = api_set_pixel;
    api->fill_rect = api_fill_rect;
    api->draw_glyph = api_draw_glyph;
    api->set_color_mode = api_set_color_mode;
    api->set_resolution = api_set_resolution;
    api->read_key = api_read_key;
    api->framebuffer_addr = api_framebuffer_addr;
    api->video_mode_count = api_video_mode_count;
    api->video_mode_info = api_video_mode_info;
    api->stop_task_force = api_stop_task_force;
    api->spawn_task = api_spawn_task;

    log_msg("OK", "tat_api v%u initialized (%u bytes)",
            TAT_API_ABI, api->size);
}

void api_set_args(int argc, char **argv)
{
    struct tat_api *api = (struct tat_api *)TAT_API_ADDR;
    int i;

    api->argc = argc;
    for (i = 0; i < TAT_MAX_ARGS; i++)
        api->argv[i] = (i < argc) ? argv[i] : 0;
}

struct tat_api *api_table(void)
{
    return (struct tat_api *)TAT_API_ADDR;
}
