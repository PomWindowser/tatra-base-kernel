/*
 * kernel.h - Internal kernel interfaces.
 * Everything here is kernel-private; the public Ring 3 contracts live in
 * tat_api.h and to_api.h because tools and drivers are compiled separately.
 *
 * Author: PomWindowser, 2026
 */
#ifndef TATRA_KERNEL_H
#define TATRA_KERNEL_H

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef signed int i32;
typedef signed long long i64;
typedef unsigned int usize;

#define KERNEL_VERSION "Tatra OS 0.2.0-Krivan-Preview"
#define KERNEL_ARCH "32x"
#define TAT_API_ADDR 0x00090000u
#define TO_API_ADDR  0x00091000u
#define TOOL_ADDR    0x00080000u
#define TOOL_WINDOW  0x00010000u
#define DRIVER_ADDR  0x00070000u
#define DRIVER_WINDOW 0x00010000u
#define AP_STACK_TOP 0x0006F000u
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define SEL_KCODE 0x08u
#define SEL_KDATA 0x10u
#define SEL_TSS   0x18u
#define SEL_UCODE 0x23u
#define SEL_UDATA 0x2Bu

#include <stdarg.h>
#include "tat_api.h"
#include "bootinfo.h"

/* ------------------------------------------------------------------ util */
usize kstrlen(const char *s);
int kstrcmp(const char *a, const char *b);
int kstrncmp(const char *a, const char *b, usize n);
char *kstrcpy(char *dst, const char *src);
char *kstrncpy(char *dst, const char *src, usize n);
void *kmemset(void *dst, int value, usize n);
void *kmemcpy(void *dst, const void *src, usize n);
void *kmemmove(void *dst, const void *src, usize n);
int ksnprintf(char *out, usize cap, const char *fmt, ...);
int kvsnprintf(char *out, usize cap, const char *fmt, va_list ap);
u32 kcrc32(const void *data, usize size);
u32 kstrtoul(const char *s);
void kstrlower(char *s);
u32 khash_password(const char *name, const char *password);

/* --------------------------------------------------------------- console */
struct con_ops {
    void (*clear)(u32 color);
    void (*fill)(int x, int y, int w, int h, u32 color);
    void (*glyph)(int x, int y, char c, u32 fg, u32 bg);
};

void serial_init(void);
void serial_putc(char c);
void serial_puts(const char *s);
void console_init(const struct boot_info *bi);
int console_set_framebuffer(u32 addr, u32 pitch, u32 width, u32 height, u32 bpp);
u8 inb(u16 port);
void outb(u16 port, u8 value);
u16 inw(u16 port);
void outw(u16 port, u16 value);
u32 inl(u16 port);
void outl(u16 port, u32 value);
void io_wait(void);
void console_use_driver(const struct con_ops *ops);
void console_use_fallback(void);
int console_has_framebuffer(void);
void console_clear(void);
void console_set_color(u32 fg, u32 bg);
int console_set_color_mode(const char *mode);
const char *console_color_mode(void);
void console_fill(int x, int y, int w, int h, u32 color);
void console_fill_screen(u32 color);
void console_draw_glyph(int x, int y, char c, u32 fg, u32 bg);
void console_putc(char c);
void console_puts(const char *s);
void console_printf(const char *fmt, ...);
void console_gotoxy(int x, int y);
int console_cursor_x(void);
int console_cursor_y(void);
int console_cols(void);
int console_rows(void);
int console_read_line(char *out, u32 cap, int secret);

void log_init(void);
void log_msg(const char *level, const char *fmt, ...);
void log_flush_pending(void);
void log_set_video(int on);
u32 log_recent_copy(char *out, u32 cap);

/* ------------------------------------------------------------ descriptor */
void gdt_init(void);
void idt_init(void);
void idt_load(void);

/* TSS management - required for ring 3 entry and task switching. */
void tss_load(void);
void tss_set_kernel_stack(u32 stack_top);

struct regs {
    u32 gs, fs, es, ds;
    u32 edi, esi, ebp, esp, ebx, edx, ecx, eax;
    u32 vec, err;
    u32 eip, cs, eflags;
    u32 useresp, ss;
};

extern void gdt_load(void *gdtr);
extern void idt_load_ptr(void *idtr);
extern void sched_enter(u32 esp) __attribute__((noreturn));
extern void isr_stub_table(void);
extern void ap_tramp_start(void);
extern void ap_tramp_end(void);
extern int user_call(u32 entry, u32 useresp, u32 *saved_esp);
extern void user_leave(u32 saved_esp, int result) __attribute__((noreturn));
extern void syscall_stub(void);

/* ------------------------------------------------------------------- irq */
void irq_init(void);
void timer_init(void);
u32 timer_ticks(void);
u32 timer_uptime_ms(void);
void timer_wait_ms(u32 ms);
void pic_mask(u32 irq);
void pic_unmask(u32 irq);
int irq_register(u32 irq, int (*fn)(void *ctx), void *ctx);
void irq_eoi(u32 irq);
void irq_dispatch(u32 irq, struct regs *r);
int sched_resched_pending(void);

void keyboard_init(void);
int kbd_get(void);
int kbd_wait(void);
void kbd_push(int key);

#define KEY_UP    0x100
#define KEY_DOWN  0x101
#define KEY_ALT_F1 0x102
#define KEY_LEFT  0x103
#define KEY_RIGHT 0x104
#define KEY_F2    0x105
#define KEY_F3    0x106
#define KEY_F4    0x107
#define KEY_F5    0x108
#define KEY_MARK  0xFF
#define KEY_ESC   0x1B
#define KEY_ENTER '\n'
#define KEY_BACK  0x08

/* ------------------------------------------------------------------ time */
void pit_start(void);
u32 pit_hz(void);

/* --------------------------------------------------------------- paging */
void paging_init(void);
int paging_ensure_identity(u32 base, u32 size);
int paging_allow_user_range(u32 base, u32 size);

/* ------------------------------------------------------------------ vbe */
struct vbe_mode_result {
    u32 mode;
    u32 width;
    u32 height;
    u32 bpp;
    u32 pitch;
    u32 phys;
    u32 status;
};

void vbe_probe_modes(void);
u32 vbe_mode_count(void);
int vbe_mode_get(u32 index, u32 *mode, u32 *width, u32 *height,
                 u32 *bpp, u32 *pitch);
int vbe_set_mode(u32 width, u32 height, u32 bpp,
                 struct vbe_mode_result *out);

/* ------------------------------------------------------------------ heap */
void heap_init(void);
u32 heap_alloc(u32 size, u32 align);
void heap_free(void *ptr);
u32 heap_used(void);
u32 heap_total(void);

/* ------------------------------------------------------------------ smp */
void smp_init(void);
u32 smp_cpu_count(void);
u32 smp_core_id(void);
u32 smp_online(void);
void smp_online_add(void);

/* ------------------------------------------------------------- scheduler */
struct task;
void sched_init(void);
struct task *task_create(const char *name, void (*entry)(void));
void sched_start(void) __attribute__((noreturn));
u32 schedule_from_irq(struct regs *r);
struct task *current_task(void);
u32 sched_task_count(void);
void sched_print_tasks(void);
const char *sched_current_name(void);
u32 sched_current_ring(void);
u32 sched_current_kernel_top(void);
u32 sched_tick_count(void);

/* Task control */
int sched_task_stop(const char *name);
int sched_task_stop_force(const char *name);
int sched_spawn_task(const char *path, char *name_out, u32 name_cap);
int sched_current_alive(void);

/* Ring 3 bookkeeping. A task that is inside a synchronous user_call owns a
 * kernel continuation frame on its stack; tool_exit_esp keeps the address of
 * that frame (0 when the task is not inside user mode) so the TOOL_EXIT
 * syscall and a faulting user program can return through it. */
extern u32 tool_exit_esp;
void sched_set_tool_exit(u32 saved_esp);
u32 sched_tool_exit(void);
void sched_exit_current(u32 result) __attribute__((noreturn));
void sched_user_saved_esp(u32 saved_esp);
void sched_restore_entry_tss(void);

void sched_set_shell_exit(int value);
int sched_shell_exit(void);
void sched_set_panic(int on);
struct task *sched_create_shell_task(void);

void sched_service_entry(void);
void sched_idle_entry(void);
void sched_worker0_entry(void);
void sched_worker1_entry(void);
void userspace_ring3_entry(void);

/* -------------------------------------------------------------------- ata */
#define ATA_MAX_DEVICES 4
#define ATA_KIND_ATA    0
#define ATA_KIND_ATAPI  1
#define ATA_STATE_READY        0
#define ATA_STATE_NO_CAPACITY  1
#define ATA_STATE_INACCESSIBLE 2
struct ata_device_info {
    int channel;
    int drive;
    int kind;
    u32 bios_drive;
    u32 sectors;
    int state;
    char model[41];
};
int ata_scan(void);
int ata_device_count(void);
const struct ata_device_info *ata_device_get(int index);
int ata_select_device(int index);
int ata_select_bios(u32 bios_drive);
int ata_init(void);
int ata_ready(void);
u32 ata_total_sectors(void);
int ata_read_sector(u32 lba, void *buffer);
int ata_write_sector(u32 lba, const void *buffer);
int ata_flush(void);

/* ------------------------------------------------------------------ fat32 */
#define FAT32_ATTR_HIDDEN 0x02u
#define FAT32_ATTR_DIR    0x10u
#define FAT32_MAX_VOLUMES 8

struct fat32_entry {
    char name[64];
    u8 attr;
    u8 short_name[11];
    u32 first_cluster;
    u32 size;
    u32 crc;
};

typedef int (*fat32_dir_cb)(const struct fat32_entry *entry, void *ctx);

int fat32_mount(void);
int fat32_mount_volume(int volume, int ata_device, u32 part_lba,
                       u32 part_sectors);
int fat32_format_volume(int volume, int ata_device, u32 part_lba,
                        u32 part_sectors, const u8 *mbr);
int fat32_select_volume(int volume);
int fat32_format(u32 part_lba, u32 part_sectors, const u8 *mbr);
int fat32_sync(void);
u32 fat32_root_cluster(void);
u32 fat32_cluster_count(void);
u32 fat32_partition_lba(void);
u32 fat32_partition_sectors(void);
int fat32_volume_lba(int volume, u32 *lba, u32 *sectors);
int fat32_list_dir(u32 dir_cluster, fat32_dir_cb cb, void *ctx);
int fat32_lookup(u32 dir_cluster, const char *name, struct fat32_entry *out);
int fat32_read_file_data(u32 first_cluster, u32 size, u8 *out);
int fat32_read_file_data_at(u32 first_cluster, u32 file_size, u32 offset,
                            u32 size, u8 *out);
int fat32_mkdir(u32 parent_cluster, const char *name, int hidden, u32 *new_cluster);
int fat32_create_file(u32 parent_cluster, const char *name, const u8 *data,
                      u32 size, u32 *new_cluster);
int fat32_delete(u32 parent_cluster, const char *name, u32 first_cluster,
                 int is_dir);
int fat32_set_hidden(u32 parent_cluster, const char *name, int hidden);

/* --------------------------------------------------------------- install */
int install_boot_pending(void);
void install_run(void) __attribute__((noreturn));

/* --------------------------------------------------------------- drives */
#define DRIVE_MAX 16
struct drive_info {
    char letter;
    char source_letter; /* hardware-detected letter, stable key in drives.cfg */
    int ata_device;
    int fat_volume;
    int present;
    int mounted;
    u8 partition_type;
    u32 part_lba;
    u32 part_sectors;
    u32 sectors;
    u32 flags;
    char kind[24];
    char label[32];
};

void drives_init(void);
int drives_count(void);
struct drive_info *drives_get(int index);
struct drive_info *drives_find(const char *path_or_letter);
struct drive_info *drives_find_letter(char letter);
int drives_recovery_index(void);
int drives_letter_accessible(char letter);
int drives_set_flag(char letter, u32 flags, int on);
void drives_set_recovery_visible(int on);
int drives_is_critical(char letter);
const char *drives_kind_name(int flags);
int drives_save_policy(void);
int drives_load_policy(void);
int drives_ensure_policy(void);
int drives_wipe(char letter);

/* --------------------------------------------------------------- users */
#define USERS_MAX 32
#define USER_NAME_MAX 20
#define USER_HOME_ROOT "C:/norm/users"
void users_init(void);
int users_setup_wizard(void);
int users_first_boot_needed(void);
void users_set_session_guest(void);
const char *users_current(void);
int users_is_admin(void);
int users_sudo_active(void);
void users_sudo_clear(void);
int users_add(const char *name, const char *password, int admin);
int users_delete(const char *name);
int users_passwd(const char *name, const char *old_password,
                 const char *new_password);
int users_sudo(const char *password);
int users_login(const char *name, const char *password);
void users_logout(void);
int users_count(void);
int users_get(int index, char *name, u32 cap, int *admin);
int users_save(void);

/* ------------------------------------------------------------------- vfs */
#define VFS_DIR  1
#define VFS_FILE 2

struct vnode;
void vfs_mount(void);
struct vnode *vfs_root(void);
struct vnode *vfs_lookup(const char *path);
struct vnode *vfs_lookup_at(struct vnode *start, const char *path);
int vfs_mkdir(const char *path, int hidden);
int vfs_set_hidden(const char *path, int hidden);
int vfs_remove(const char *path, u32 flags);
int vfs_list(const char *path, u32 flags);
void vfs_getcwd(char *out, u32 cap);
int vfs_chdir(const char *path);
int vfs_exists(const char *path);
int vfs_ready(void);
int vfs_read_file(const char *path, void *buffer, u32 cap);
int vfs_read_at(const char *path, u32 offset, void *buffer, u32 cap);
int vfs_write_file(const char *path, const void *data, u32 size, int hidden);
u32 vfs_file_size(const char *path);
u32 vfs_node_count(void);
u32 vfs_hidden_unlocked(void);
void vfs_set_hidden_unlocked(int unlocked);
void vfs_set_ls_mode(u32 mode);
u32 vfs_get_ls_mode(void);
const char *vfs_node_name(struct vnode *node);
int vfs_node_is_dir(struct vnode *node);
int vfs_node_is_hidden(struct vnode *node);
struct vnode *vfs_node_first_child(struct vnode *node);
struct vnode *vfs_node_next(struct vnode *node);
int vfs_resolve_path(const char *path, char *out, u32 cap);
int vfs_ensure_dirs(const char *path);
int vfs_copy_exact(const char *src, const char *dst, int overwrite);
int vfs_integrity_check(char *first_bad, u32 cap);
int vfs_load_manifest(void);
int vfs_manifest_present(char drive);
int vfs_collect_missing(char *out, u32 cap);
/* Appends one "<drive>:/path" line to a missing-entry report. */
void vfs_note_missing(char *out, u32 cap, u32 *used, const char *path);
int vfs_auto_repair(void);
void vfs_set_recovery(int on);
int vfs_recovery_mode(void);
void vfs_set_internal(int on);
int vfs_internal_mode(void);
int vfs_path_protected(const char *path);
int vfs_format_drive_volume(int volume);
int vfs_refresh_drive(const char *letter);
void vfs_drop_node(int volume);
void boot_integrity_gate(void);
int recovery_shell_take_pending(void);
int recovery_shell_menu(void);

/* Recovery tool validation */
int vfs_check_optional_tools(void);

/* ------------------------------------------------------------- installer */
/* FAT32 volume slots used before the drive table exists (C: = 1, R: = 2).
 * The addresses are recorded when the installer plans the layout and are 0
 * on a normal boot. */
u32 install_partition_lba(u8 volume);
u32 install_partition_sectors(u8 volume);
/* Records the planned C:/R: partition addresses in the boot contract. */
void boot_contract_publish_volumes(const u32 *lba, const u32 *sectors);

/* --------------------------------------------------------------- bootcfg */
void boot_config_load(void);
int boot_config_loaded(void);
const char *boot_config_path(void);
const char *boot_config_bootstrap_path(void);
const char *boot_config_version(void);
const char *boot_config_kernel_path(void);
const char *boot_config_shell_path(void);
const char *boot_config_display_path(void);
const char *boot_config_tools_dir(void);
const char *boot_config_manifest_path(void);
const char *boot_config_users_path(void);
const char *boot_config_drives_path(void);
const char *boot_config_tat_api_path(void);
const char *boot_config_to_api_path(void);
const char *boot_config_recovery_path(void);
const char *boot_config_mode(void);

/* --------------------------------------------------------------- drivers */
struct driver_info {
    u32 loaded;
    u32 size;
    const char *name;
    u32 magic;
};

void driver_load(void);
void driver_unload(void);
const struct driver_info *driver_status(void);
const struct con_ops *driver_console_ops(void);
void driver_tick(u32 ticks);
void driver_update_video(u32 fb, u32 pitch, u32 width, u32 height, u32 bpp);
int driver_self_test(void);
int driver_display_test(void);

/* ------------------------------------------------------------------- api */
void api_init(void);
int api_is_ready(void);
void api_set_args(int argc, char **argv);
struct tat_api *api_table(void);
int syscall_dispatch(struct regs *r);
int user_run_tool(const char *path, int argc, char **argv);
int user_ptr_ok(u32 addr, u32 len);
int user_copy_string(char *dst, u32 src, u32 cap);
int user_copy_in(void *dst, u32 src, u32 len);
int user_copy_out(u32 dst, const void *src, u32 len);
int api_get_screen_info(unsigned int *w, unsigned int *h,
                        unsigned int *bpp, unsigned int *pitch);
void api_set_pixel(unsigned int x, unsigned int y, unsigned int color);
void api_fill_rect(unsigned int x, unsigned int y,
                   unsigned int w, unsigned int h, unsigned int color);
int api_draw_glyph(unsigned int x, unsigned int y, char c,
                   unsigned int fg, unsigned int bg);
int api_set_color_mode(unsigned int mode);
int api_set_resolution(unsigned int w, unsigned int h, unsigned int bpp);
unsigned int api_read_key(void);
unsigned int api_framebuffer_addr(void);
int api_video_mode_count(void);
int api_video_mode_info(unsigned int index, unsigned int *w, unsigned int *h,
                        unsigned int *bpp);

/* --------------------------------------------------------------- systems */
void kernel_panic(const char *reason, int recoverable);
void panic_with_frame(struct regs *r, const char *reason);
void power_shutdown(void) __attribute__((noreturn));
void power_reboot(void) __attribute__((noreturn));
void power_triple_fault(void) __attribute__((noreturn));
const char *kernel_version(void);
const char *cpu_mode(void);
const char *cpu_vendor(void);
const char *cpu_brand(void);
u32 boot_mmap_count(void);
u32 boot_memory_kb(void);
const struct boot_info *boot_info_get(void);
void cpu_init(void);

#endif /* TATRA_KERNEL_H */
