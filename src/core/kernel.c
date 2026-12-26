/*
 * kernel.c - Boot order and the top-level kernel state.
 * Serial comes first so an early fault is still visible, paging precedes
 * framebuffer access, descriptors precede interrupts, and the
 * fallback console before the driver, and only then VFS, integrity check and
 * the scheduler. Nothing that can allocate runs inside an interrupt.
 *
 * Author: PomWindowser, 2026
 */
#include "kernel.h"

static struct boot_info boot_copy;
static char cpu_vendor_text[13];
static char cpu_brand_text[49];

const struct boot_info *boot_info_get(void)
{
    return &boot_copy;
}

const char *kernel_version(void)
{
    return KERNEL_VERSION;
}

static inline void cpuid(u32 leaf, u32 *a, u32 *b, u32 *c, u32 *d)
{
    asm volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                 : "a"(leaf), "c"(0));
}

void cpu_init(void)
{
    u32 a, b, c, d;
    char vendor[13];
    u32 max_ext, regs[4], i;

    cpuid(0, &a, &b, &c, &d);
    *(u32 *)&vendor[0] = b;
    *(u32 *)&vendor[4] = d;
    *(u32 *)&vendor[8] = c;
    vendor[12] = '\0';
    kstrncpy(cpu_vendor_text, vendor, sizeof(cpu_vendor_text));

    cpuid(0x80000000u, &max_ext, &b, &c, &d);
    if (max_ext >= 0x80000004u) {
        for (i = 0; i < 3; i++) {
            cpuid(0x80000002u + i, &regs[0], &regs[1], &regs[2], &regs[3]);
            kmemcpy(cpu_brand_text + i * 16u, regs, 16);
        }
        cpu_brand_text[48] = '\0';
    } else {
        kstrncpy(cpu_brand_text, vendor, sizeof(cpu_brand_text));
    }

    cpuid(1, &a, &b, &c, &d);
    log_msg("INFO", "CPU %s, family %u model %u stepping %u", vendor,
            (a >> 8) & 0xF, (a >> 4) & 0xF, a & 0xF);
    log_msg("INFO", "CPUID check passed; staying in %s protected mode", KERNEL_ARCH);
}

const char *cpu_mode(void) { return KERNEL_ARCH; }
const char *cpu_vendor(void) { return cpu_vendor_text; }
const char *cpu_brand(void) { return cpu_brand_text; }

u32 boot_mmap_count(void)
{
    return boot_copy.mmap_count;
}

u32 boot_memory_kb(void)
{
    const struct boot_mmap_entry *entries =
        (const struct boot_mmap_entry *)boot_copy.mmap_addr;
    u64 total = 0;
    u32 i;

    if (!boot_copy.mmap_addr || boot_copy.mmap_count > BOOT_MMAP_MAX)
        return 0;

    for (i = 0; i < boot_copy.mmap_count; i++)
        if (entries[i].type == 1)
            total += entries[i].length;

    total >>= 10;
    if (total > 0xFFFFFFFFull)
        total = 0xFFFFFFFFull;
    return (u32)total;
}

int api_get_screen_info(unsigned int *w, unsigned int *h,
                        unsigned int *bpp, unsigned int *pitch)
{
    if (!console_has_framebuffer())
        return -1;
    if (w)     *w     = boot_copy.width;
    if (h)     *h     = boot_copy.height;
    if (bpp)   *bpp   = boot_copy.bpp;
    if (pitch) *pitch = boot_copy.pitch;
    return 0;
}

void api_set_pixel(unsigned int x, unsigned int y, unsigned int color)
{
    if (x > 0x7FFFFFFFu || y > 0x7FFFFFFFu)
        return;
    console_fill((int)x, (int)y, 1, 1, color);
}

void api_fill_rect(unsigned int x, unsigned int y,
                   unsigned int w, unsigned int h, unsigned int color)
{
    if (x > 0x7FFFFFFFu || y > 0x7FFFFFFFu ||
        w > 0x7FFFFFFFu || h > 0x7FFFFFFFu ||
        w > 0x7FFFFFFFu - x || h > 0x7FFFFFFFu - y)
        return;
    console_fill((int)x, (int)y, (int)w, (int)h, color);
}

int api_draw_glyph(unsigned int x, unsigned int y, char c,
                   unsigned int fg, unsigned int bg)
{
    if (x > 0x7FFFFFFFu || y > 0x7FFFFFFFu)
        return -1;
    console_draw_glyph((int)x, (int)y, c, fg, bg);
    return 0;
}

int api_set_color_mode(unsigned int mode)
{
    const char *name;
    switch (mode) {
        case TAT_COLOR_NORMAL:     name = "normal";     break;
        case TAT_COLOR_MONOCHROME: name = "monochrome"; break;
        case TAT_COLOR_AMBER:      name = "amber";      break;
        case TAT_COLOR_GREEN:      name = "green";      break;
        case TAT_COLOR_16:         name = "16";         break;
        default: return -1;
    }
    return console_set_color_mode(name);
}

int api_set_resolution(unsigned int w, unsigned int h, unsigned int bpp)
{
    struct vbe_mode_result mode;

    if (bpp != 32) {
        log_msg("WARN", "res: only 32 bpp modes are supported");
        return -1;
    }
    if (vbe_set_mode(w, h, bpp, &mode) != 0) {
        log_msg("WARN", "res: no working 32bpp VBE mode for %ux%u", w, h);
        return -1;
    }

    if (console_set_framebuffer(mode.phys, mode.pitch, mode.width,
                                mode.height, mode.bpp) != 0) {
        log_msg("ERROR", "res: framebuffer geometry rejected after VBE switch");
        return -1;
    }
    driver_update_video(mode.phys, mode.pitch, mode.width, mode.height, mode.bpp);

    boot_copy.framebuffer = mode.phys;
    boot_copy.pitch = mode.pitch;
    boot_copy.width = mode.width;
    boot_copy.height = mode.height;
    boot_copy.bpp = mode.bpp;
    boot_copy.active_mode = mode.mode;

    console_clear();
    log_msg("OK", "display mode %ux%u %u bpp, pitch %u, lfb 0x%x",
            mode.width, mode.height, mode.bpp, mode.pitch, mode.phys);
    return 0;
}

unsigned int api_read_key(void)
{
    int key = kbd_get();
    return (key > 0) ? (unsigned int)key : 0u;
}

unsigned int api_framebuffer_addr(void)
{
    u64 bytes;

    if (!console_has_framebuffer())
        return 0u;
    bytes = (u64)boot_copy.pitch * boot_copy.height;
    if (!bytes || bytes > 0xFFFFFFFFull ||
        paging_allow_user_range(boot_copy.framebuffer, (u32)bytes) != 0)
        return 0u;
    return boot_copy.framebuffer;
}

int api_video_mode_count(void)
{
    return (int)vbe_mode_count();
}

int api_video_mode_info(unsigned int index, unsigned int *w, unsigned int *h,
                        unsigned int *bpp)
{
    u32 width = 0;
    u32 height = 0;
    u32 bits = 0;
    u32 mode = 0;
    u32 pitch = 0;

    if (vbe_mode_get(index, &mode, &width, &height, &bits, &pitch) != 0)
        return -1;
    if (w)
        *w = width;
    if (h)
        *h = height;
    if (bpp)
        *bpp = bits;
    return 0;
}

void kmain(void)
{
    struct task *task;

    serial_init();
    log_init();

    kmemcpy(&boot_copy, (const void *)BOOT_INFO_ADDR, sizeof(boot_copy));
    if (boot_copy.magic != BOOT_INFO_MAGIC) {
        serial_puts("Tatra: boot info magic missing\n");
        for (;;)
            __asm__ volatile("cli; hlt");
    }

    heap_init();
    paging_init();
    gdt_init();
    idt_init();
    irq_init();
    keyboard_init();
    timer_init();
    __asm__ volatile("sti");  /* timestamps and the keyboard start here */

    console_init(&boot_copy);
    log_flush_pending();

    log_msg("OK", "%s booting on %s (%u MiB reported)",
            KERNEL_VERSION, KERNEL_ARCH, boot_memory_kb() / 1024u);

    if (console_has_framebuffer())
        log_msg("OK", "framebuffer %ux%u %u bpp at 0x%x, pitch %u",
                boot_copy.width, boot_copy.height, boot_copy.bpp,
                boot_copy.framebuffer, boot_copy.pitch);
    else
        log_msg("WARN", "VBE mode unavailable, falling back to text console");

    if (install_boot_pending())
        install_run();

    cpu_init();
    smp_init();
    vbe_probe_modes();
    drives_init();
    drives_load_policy();
    vfs_mount();
    boot_config_load();
    if (!boot_config_loaded()) {
        char why[TAT_PATH_MAX + 32u];
        ksnprintf(why, sizeof(why), "%s missing or invalid",
                  boot_config_bootstrap_path());
        kernel_panic(why, 0);
    }
    if (vfs_load_manifest() != 0)
        log_msg("WARN", "release manifest %s is missing or unreadable",
                boot_config_manifest_path());
    drives_ensure_policy();
    users_init();
    boot_integrity_gate();
    api_init();
    if (!api_is_ready()) {
        char why[TAT_PATH_MAX + 32u];
        ksnprintf(why, sizeof(why), "%s missing or invalid",
                  boot_config_tat_api_path());
        kernel_panic(why, 0);
    }
    driver_load();

    /* A fresh installation has no administrator yet; the wizard creates the
     * first one and signs into it. A damaged account database only rebuilds
     * the guest account, so the wizard runs again in that case. */
    if (users_setup_wizard() != 0 && users_first_boot_needed())
        log_msg("WARN", "setup wizard could not create an administrator");

    log_msg("OK", "heap %u/%u bytes, %u vfs nodes",
            heap_used(), heap_total(), vfs_node_count());

    sched_init();

    if (recovery_shell_take_pending()) {
        vfs_set_internal(0);
        vfs_set_recovery(1);
        vfs_set_hidden_unlocked(1);
        log_msg("OK", "recovery shell queued as a Ring 3 task");
    }

    task = sched_create_shell_task();
    if (!task)
        kernel_panic("cannot create Ring 3 shell task", 0);

    {
        const char *kernel_leaf = boot_config_kernel_path();
        const char *display_leaf = boot_config_display_path();
        const char *p;
        for (p = boot_config_kernel_path(); *p; p++)
            if (*p == '/' || *p == '\\')
                kernel_leaf = p + 1;
        for (p = boot_config_display_path(); *p; p++)
            if (*p == '/' || *p == '\\')
                display_leaf = p + 1;
        if (!task_create(kernel_leaf, sched_service_entry))
            kernel_panic("cannot register kernel task", 0);
        if (!task_create(display_leaf, sched_service_entry))
            kernel_panic("cannot register display task", 0);
    }
    if (!task_create("idle", sched_idle_entry))
        kernel_panic("cannot create idle task", 0);
    if (!task_create("worker0", sched_worker0_entry))
        kernel_panic("cannot create ring0 worker", 0);
    if (!task_create("worker1", sched_worker1_entry))
        kernel_panic("cannot create worker1", 0);

    log_msg("OK", "scheduler online: %u tasks, tools in Ring 3",
        sched_task_count());

    /* Keep runtime logs off the interactive shell. */
    log_set_video(0);

    sched_start();
}
