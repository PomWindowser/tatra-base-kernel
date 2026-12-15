/*
 * kernel.h - Internal kernel interfaces.
 * Everything here is kernel-private; the public contracts live in tat_api.h and
 * to_api.h because tools and drivers are compiled separately from the kernel.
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

#define KERNEL_VERSION "Tatra Base Kernel 0.1.0"
#define KERNEL_ARCH "32x"
#define TAT_API_ADDR 0x00090000u
#define TO_API_ADDR  0x00091000u
#define TOOL_ADDR    0x00080000u
#define TOOL_WINDOW  0x00010000u
#define DRIVER_ADDR  0x00070000u
#define DRIVER_WINDOW 0x00010000u
#define AP_STACK_TOP 0x0006F000u
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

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

void log_init(void);
void log_msg(const char *level, const char *fmt, ...);
void log_flush_pending(void);
void log_set_video(int on);

/* ------------------------------------------------------------ descriptor */
void gdt_init(void);
void idt_init(void);
void idt_load(void);

/* TSS management - REQUIRED for task switching and ring transitions */
void tss_load(void);
void tss_set_kernel_stack(u32 stack_top);

struct regs {
    u32 gs, fs, es, ds;
    u32 edi, esi, ebp, esp, ebx, edx, ecx, eax;
    u32 vec, err;
    u32 eip, cs, eflags;
};

extern void gdt_load(void *gdtr);
extern void idt_load_ptr(void *idtr);
extern void sched_enter(u32 esp) __attribute__((noreturn));
extern void isr_stub_table(void);
extern void ap_tramp_start(void);
extern void ap_tramp_end(void);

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
u32 sched_tick_count(void);

/* Task control - CORRECT NAME matches api.c usage */
int sched_task_stop(const char *name);
int sched_task_stop_force(const char *name);
int sched_spawn_task(const char *path, char *name_out, u32 name_cap);
int sched_current_alive(void);

void sched_set_shell_exit(int value);
int sched_shell_exit(void);
void sched_set_panic(int on);

void sched_service_entry(void);
void sched_idle_entry(void);
void sched_worker0_entry(void);
void sched_worker1_entry(void);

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
int vfs_read_file(const char *path, void *buffer, u32 cap);
u32 vfs_file_size(const char *path);
u32 vfs_node_count(void);
u32 vfs_hidden_unlocked(void);
void vfs_set_hidden_unlocked(int unlocked);
void vfs_set_ls_mode(u32 mode);
u32 vfs_get_ls_mode(void);
const char *vfs_node_name(struct vnode *node);
int vfs_node_is_dir(struct vnode *node);
int vfs_integrity_check(char *first_bad, u32 cap);
int vfs_auto_repair(void);
void vfs_set_recovery(int on);
void boot_integrity_gate(void);

/* Recovery tool validation - REQUIRED by recovery.c */
int vfs_check_optional_tools(void);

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
void api_set_args(int argc, char **argv);
struct tat_api *api_table(void);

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

/* ----------------------------------------------------------------- shell */
void shell_main(void);
void shell_recovery(void);
void shell_set_recovery(int on);
int shell_running(void);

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