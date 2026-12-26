/*
 * panic.c - The high-contrast panic screen and its recovery rules.
 *
 * Prints ring, task, core, vector, error code, registers and uptime to the
 * screen and COM1. Recoverable panics (panic.tat, int3) return on R or Enter;
 * everything else counts down for ten seconds and reboots.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

#define PANIC_BG 0x00CC0000u
#define CRASH_REPORT_CAP 8192u

static char crash_report[CRASH_REPORT_CAP];

static void panic_clear_framebuffer(void)
{
    const struct boot_info *bi = boot_info_get();
    u64 total;
    u32 bytes;
    u32 i;
    u8 *p;

    if (!console_has_framebuffer() || !bi || !bi->framebuffer)
        return;
    if (bi->bpp != 24 && bi->bpp != 32)
        return;
    total = (u64)bi->pitch * (u64)bi->height;
    if (total == 0 || total > 0xFFFFFFFFull)
        return;
    bytes = (u32)total;
    p = (u8 *)bi->framebuffer;
    if (bi->bpp == 32) {
        u32 *p32 = (u32 *)p;
        u32 words = bytes / 4u;
        for (i = 0; i < words; i++)
            p32[i] = PANIC_BG;
        for (i = words * 4u; i < bytes; i++)
            p[i] = 0xCCu;
    } else {
        u32 pixels = bytes / 3u;
        for (i = 0; i < pixels; i++) {
            p[i * 3u] = 0u;
            p[i * 3u + 1u] = 0u;
            p[i * 3u + 2u] = 0xCCu;
        }
        for (i = pixels * 3u; i < bytes; i++)
            p[i] = 0xCCu;
    }
}

static void panic_banner(void)
{
    console_set_color_mode("normal");
    panic_clear_framebuffer();
    console_set_color(0x00FFFFFFu, PANIC_BG);
    console_clear();
    console_fill(0, 0, console_cols() * 12, 16, PANIC_BG);
    console_gotoxy(0, 0);
    console_puts(" KERNEL PANIC ");
    console_set_color(0x00FFFFFFu, PANIC_BG);
}

static void panic_line(const char *label, const char *value)
{
    console_printf("%-16s %s\n", label, value);
}

static u32 report_append(char *buf, u32 cap, u32 used, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (used >= cap)
        return used;
    va_start(ap, fmt);
    n = kvsnprintf(buf + used, cap - used, fmt, ap);
    va_end(ap);
    if (n < 0)
        n = 0;
    if ((u32)n >= cap - used)
        return cap - 1u;
    return used + (u32)n;
}

static int save_crash_report(const char *report, u32 size, char *path_out,
                             u32 cap)
{
    char path[64];
    int i;

    if (path_out && cap)
        path_out[0] = '\0';
    if (!vfs_ready())
        return -1;
    if (!vfs_exists("C:/crashes")) {
        if (vfs_mkdir("C:/crashes", 0) != 0 &&
            !vfs_exists("C:/crashes"))
            return -1;
    }
    ksnprintf(path, sizeof(path), "C:/crashes/log.txt");
    if (vfs_exists(path)) {
        for (i = 1; i < 1000; i++) {
            ksnprintf(path, sizeof(path), "C:/crashes/log(%d).txt", i);
            if (!vfs_exists(path))
                break;
        }
        if (i >= 1000)
            return -1;
    }
    if (vfs_write_file(path, report, size, 0) != 0)
        return -1;
    if (path_out && cap)
        kstrncpy(path_out, path, cap);
    return 0;
}

static u32 build_crash_report(const char *reason, int recoverable,
                              u32 error_code, u32 vector, int has_frame,
                              const struct regs *r, u32 esp, u32 ebp)
{
    const u32 cap = CRASH_REPORT_CAP;
    u32 used = 0;

    used = report_append(crash_report, cap, used,
                         "Tatra OS crash report\n");
    used = report_append(crash_report, cap, used, "version: %s\n", KERNEL_VERSION);
    used = report_append(crash_report, cap, used, "error code: 0x%08x\n",
                         error_code);
    used = report_append(crash_report, cap, used, "panic message: %s\n",
                         reason ? reason : "unspecified");
    used = report_append(crash_report, cap, used, "recoverable: %s\n",
                         recoverable ? "yes" : "no");
    used = report_append(crash_report, cap, used, "mode: %s\n", KERNEL_ARCH);
    used = report_append(crash_report, cap, used, "core: %u\n", smp_core_id());
    used = report_append(crash_report, cap, used, "ring: %u\n",
                         has_frame && r ? (r->cs & 3u) : sched_current_ring());
    used = report_append(crash_report, cap, used, "task: %s\n",
                         sched_current_name());
    if (has_frame && r) {
        used = report_append(crash_report, cap, used, "vector: 0x%x\n", vector);
        used = report_append(crash_report, cap, used,
                             "frame: eip 0x%x cs 0x%x eflags 0x%x\n",
                             r->eip, r->cs, r->eflags);
        used = report_append(crash_report, cap, used,
                             "registers: eax=0x%x ebx=0x%x ecx=0x%x edx=0x%x\n",
                             r->eax, r->ebx, r->ecx, r->edx);
        used = report_append(crash_report, cap, used,
                             "registers: esi=0x%x edi=0x%x ebp=0x%x esp=0x%x\n",
                             r->esi, r->edi, r->ebp, r->esp);
    } else {
        used = report_append(crash_report, cap, used,
                             "vector: none (software panic)\n");
        used = report_append(crash_report, cap, used,
                             "registers: esp=0x%08x ebp=0x%08x\n", esp, ebp);
    }
    used = report_append(crash_report, cap, used, "uptime: %u ticks\n",
                         timer_ticks());
    used = report_append(crash_report, cap, used, "\nRecent system logs:\n");
    if (used < cap)
        used += log_recent_copy(crash_report + used, cap - used);
    return used;
}

static void panic_footer(const char *crash_path, u32 error_code)
{
    console_printf("If this is a bug, report it at "
                   "https://github.com/PomWindowser/tatra-os/issues\n");
    console_printf("Send a full screenshot, %s, error code: 0x%08x, and what you did that caused the bug / crash.\n",
                   (crash_path && crash_path[0]) ? crash_path
                                                 : "(crash log not saved)",
                   error_code);
}

static void panic_countdown_start(int *x, int *y)
{
    console_puts("\nRebooting in ");
    *x = console_cursor_x();
    *y = console_cursor_y();
    console_puts("10\n");
}

static void panic_countdown_run(int x, int y)
{
    int remaining;

    for (remaining = 10; remaining > 0; remaining--) {
        console_gotoxy(x, y);
        console_printf("%2d", remaining);
        timer_wait_ms(1000);
    }
    power_reboot();
}

void kernel_panic(const char *reason, int recoverable)
{
    char buffer[64];
    char stack_buf[64];
    char path[64];
    u32 error_code = 0;
    u32 esp;
    u32 ebp;
    int saved;
    u32 report_size;
    int cx = 0;
    int cy = 0;

    __asm__ volatile("movl %%esp, %0\n\tmovl %%ebp, %1"
                     : "=r"(esp), "=r"(ebp));

    sched_set_panic(1);
    panic_banner();
    console_set_color(0x00FFFFFFu, PANIC_BG);
    panic_line("reason:", reason ? reason : "unspecified");
    panic_line("recoverable:", recoverable ? "yes" : "no");
    panic_line("version:", KERNEL_VERSION);
    panic_line("mode:", KERNEL_ARCH);
    ksnprintf(buffer, sizeof(buffer), "%u", smp_core_id());
    panic_line("core:", buffer);
    ksnprintf(buffer, sizeof(buffer), "%u", sched_current_ring());
    panic_line("ring:", buffer);
    panic_line("task:", sched_current_name());
    panic_line("vector:", "none (software panic)");
    ksnprintf(buffer, sizeof(buffer), "0x%08x", error_code);
    panic_line("error:", buffer);
    ksnprintf(stack_buf, sizeof(stack_buf), "esp 0x%08x  ebp 0x%08x", esp, ebp);
    panic_line("stack:", stack_buf);
    ksnprintf(buffer, sizeof(buffer), "%u ticks", timer_ticks());
    panic_line("uptime:", buffer);
    console_puts("\nPanic details were also written to COM1.\n");

    log_msg("ERROR", "PANIC: %s (recoverable=%s, ring=%u, task=%s)",
            reason ? reason : "unspecified", recoverable ? "yes" : "no",
            sched_current_ring(), sched_current_name());
    console_set_color(0x00FFFFFFu, PANIC_BG);

    report_size = build_crash_report(reason, recoverable, error_code, 0, 0,
                                     0, esp, ebp);
    saved = save_crash_report(crash_report, report_size, path, sizeof(path)) == 0;
    if (saved)
        console_printf("Crash log: %s\n", path);
    else
        console_puts("Crash log: not saved\n");

    if (recoverable) {
        console_puts("\nPress R or Enter to return to the shell.\n\n");
        panic_footer(saved ? path : 0, error_code);
        for (;;) {
            int key = kbd_wait();
            if (key == 'r' || key == 'R' || key == '\n') {
                console_set_color(0x00D8E0E8u, 0x00000000u);
                console_clear();
                sched_set_panic(0);
                return;
            }
        }
    }

    panic_countdown_start(&cx, &cy);
    panic_footer(saved ? path : 0, error_code);
    panic_countdown_run(cx, cy);
}

void panic_with_frame(struct regs *r, const char *reason)
{
    char buffer[96];
    char path[64];
    u32 error_code;
    u32 vector;
    int saved;
    u32 report_size;
    int cx = 0;
    int cy = 0;

    if (!r) {
        kernel_panic(reason ? reason : "exception", 0);
        return;
    }
    error_code = r->err;
    vector = r->vec;

    sched_set_panic(1);
    panic_banner();
    console_set_color(0x00FFFFFFu, PANIC_BG);
    panic_line("reason:", reason ? reason : "exception");
    panic_line("recoverable:", "no");
    panic_line("version:", KERNEL_VERSION);
    panic_line("mode:", KERNEL_ARCH);
    ksnprintf(buffer, sizeof(buffer), "%u", smp_core_id());
    panic_line("core:", buffer);
    ksnprintf(buffer, sizeof(buffer), "%u (interrupted)", (r->cs & 3));
    panic_line("ring:", buffer);
    panic_line("task:", sched_current_name());
    ksnprintf(buffer, sizeof(buffer), "0x%x", vector);
    panic_line("vector:", buffer);
    ksnprintf(buffer, sizeof(buffer), "0x%08x", error_code);
    panic_line("error:", buffer);
    ksnprintf(buffer, sizeof(buffer), "eip 0x%x  cs 0x%x  eflags 0x%x", r->eip, r->cs, r->eflags);
    panic_line("frame:", buffer);
    ksnprintf(buffer, sizeof(buffer), "eax 0x%x ebx 0x%x ecx 0x%x edx 0x%x",
              r->eax, r->ebx, r->ecx, r->edx);
    panic_line("regs:", buffer);
    ksnprintf(buffer, sizeof(buffer), "esi 0x%x edi 0x%x ebp 0x%x esp 0x%x",
              r->esi, r->edi, r->ebp, r->esp);
    panic_line("", buffer);
    ksnprintf(buffer, sizeof(buffer), "%u ticks", timer_ticks());
    panic_line("uptime:", buffer);

    log_msg("ERROR", "exception %u (%s) eip=0x%x err=0x%x ring=%u task=%s",
            r->vec, reason ? reason : "?", r->eip, r->err, r->cs & 3,
            sched_current_name());
    log_msg("ERROR", "regs eax=%x ebx=%x ecx=%x edx=%x esi=%x edi=%x ebp=%x esp=%x",
            r->eax, r->ebx, r->ecx, r->edx, r->esi, r->edi, r->ebp, r->esp);
    console_set_color(0x00FFFFFFu, PANIC_BG);

    report_size = build_crash_report(reason, 0, error_code, vector, 1, r,
                                     r->esp, r->ebp);
    saved = save_crash_report(crash_report, report_size, path, sizeof(path)) == 0;
    if (saved)
        console_printf("Crash log: %s\n", path);
    else
        console_puts("Crash log: not saved\n");

    panic_countdown_start(&cx, &cy);
    panic_footer(saved ? path : 0, error_code);
    panic_countdown_run(cx, cy);
}
