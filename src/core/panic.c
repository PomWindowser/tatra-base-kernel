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

static void panic_countdown(void)
{
    int remaining = 10;
    console_puts("\nRebooting in ");
    while (remaining > 0) {
        console_printf("%d... ", remaining);
        u32 start = timer_ticks();
        while (timer_ticks() - start < 1000)
            __asm__ volatile("sti; hlt");
        remaining--;
    }
    console_puts("\n");
    power_reboot();
}

void kernel_panic(const char *reason, int recoverable)
{
    char buffer[64];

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
    panic_line("error:", "0x00000000");
    ksnprintf(buffer, sizeof(buffer), "%u ticks", timer_ticks());
    panic_line("uptime:", buffer);
    console_puts("\nPanic details were also written to COM1.\n");

    log_msg("ERROR", "PANIC: %s (recoverable=%s, ring=%u, task=%s)",
            reason ? reason : "unspecified", recoverable ? "yes" : "no",
            sched_current_ring(), sched_current_name());

    if (recoverable) {
        console_puts("\nPress R or Enter to return to the shell.\n");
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
    panic_countdown();
}

void panic_with_frame(struct regs *r, const char *reason)
{
    char buffer[96];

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
    ksnprintf(buffer, sizeof(buffer), "0x%x", r->vec);
    panic_line("vector:", buffer);
    ksnprintf(buffer, sizeof(buffer), "0x%x", r->err);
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
    panic_countdown();
}
