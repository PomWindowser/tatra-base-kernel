/*
 * power.c - ACPI shutdown and the 8042/triple-fault reboot path.
 *
 * QEMU and most PC firmware expose the FADT PM1a control block at a different
 * address each time, so the table is parsed instead of hard-coded. The 0x604
 * write is a fallback for machines that booted without a usable FADT.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

static int table_sum(const u8 *p, int len)
{
    u8 sum = 0;
    int i;
    for (i = 0; i < len; i++)
        sum = (u8)(sum + p[i]);
    return sum == 0;
}

static const u8 *find_rsdp(void)
{
    u32 addr;
    for (addr = 0xE0000; addr < 0x100000; addr += 16) {
        const u8 *p = (const u8 *)addr;
        if (kstrncmp((const char *)p, "RSD PTR ", 8) == 0 && table_sum(p, 20))
            return p;
    }
    return 0;
}

static const u8 *find_fadt(void)
{
    const u8 *rsdp = find_rsdp();
    if (!rsdp)
        return 0;
    u32 rsdt_addr = *(const u32 *)(rsdp + 16);
    if (!rsdt_addr)
        return 0;
    const u8 *rsdt = (const u8 *)rsdt_addr;
    if (kstrncmp((const char *)rsdt, "RSDT", 4) != 0)
        return 0;
    u32 length = *(const u32 *)(rsdt + 4);
    if (length < 36 || length > 0x10000)
        return 0;
    u32 entries = (length - 36) / 4;
    for (u32 i = 0; i < entries; i++) {
        const u8 *table = (const u8 *)(*(const u32 *)(rsdt + 36 + i * 4));
        if (table && kstrncmp((const char *)table, "FACP", 4) == 0) {
            u32 table_len = *(const u32 *)(table + 4);
            if (table_len >= 108)
                return table;
        }
    }
    return 0;
}

void power_shutdown(void)
{
    const u8 *fadt = find_fadt();

    log_msg("INFO", "shutdown requested");
    console_clear();
    console_set_color(0x00D8E0E8u, 0x00000000u);
    console_puts("Tatra OS 0.2.0-Krivan-Preview is shutting down.\n");

    if (fadt) {
        u32 block = *(const u32 *)(fadt + 64);
        u16 slp_typa = *(const u16 *)(fadt + 76);
        if (block && block <= 0xFFFFu) {
            outw((u16)block, (u16)((slp_typa << 10) | 0x2000));
            timer_wait_ms(200);
        }
    }
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    outw(0x4004, 0x2000);
    timer_wait_ms(200);

    __asm__ volatile("cli");
    for (;;)
        __asm__ volatile("hlt");
}

void power_triple_fault(void)
{
    struct {
        u16 limit;
        u32 base;
    } __attribute__((packed)) null_idt = { 0, 0 };

    __asm__ volatile("cli");
    __asm__ volatile("lidt %0" : : "m"(null_idt));
    __asm__ volatile("int $3");
    for (;;)
        __asm__ volatile("hlt");
}

void power_reboot(void)
{
    log_msg("WARN", "reboot requested");
    __asm__ volatile("cli");
    /* Pulse the 8042 reset line first; it is the only path that works while
     * interrupts are off and the ACPI tables are unavailable. */
    u32 guard = 100000;
    while (guard-- && (inb(0x64) & 0x02))
        ;
    outb(0x64, 0xFE);
    for (volatile u32 i = 0; i < 5000000; i++)
        __asm__ volatile("pause");
    power_triple_fault();
}
