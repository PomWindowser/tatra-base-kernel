/*
 * smp.c - ACPI MADT (with an MP-table fallback) and AP bring-up.
 *
 * Only the BSP runs tasks: the PIT and the run queue are single-owner, and the
 * secondary cores are parked in a halted loop after proving that the INIT-
 * SIPI-SIPI trampoline works. Keeping the APs out of the scheduler avoids
 * rewriting every lock in the kernel for a system this size. The Local APIC is
 * still enabled so the IPIs are real, and the code falls back to a single core
 * if neither ACPI nor the MP table is present.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

static u32 lapic_base = 0xFEE00000u;
static u32 cpu_total = 1;
static volatile u32 ap_online;

static inline void cpuid(u32 leaf, u32 *a, u32 *b, u32 *c, u32 *d)
{
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                     : "a"(leaf), "c"(0));
}

static void delay_loops(u32 count)
{
    volatile u32 i;
    for (i = 0; i < count; i++)
        __asm__ volatile("pause");
}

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

static u32 apic_id_from_madt(const u8 *rsdp)
{
    const u8 *rsdt;
    u32 rsdt_addr;
    u32 length;
    u32 entries;
    u32 i;

    if (!rsdp)
        return 0;
    rsdt_addr = *(const u32 *)(rsdp + 16);
    if (!rsdt_addr)
        return 0;
    rsdt = (const u8 *)rsdt_addr;
    if (kstrncmp((const char *)rsdt, "RSDT", 4) != 0)
        return 0;
    length = *(const u32 *)(rsdt + 4);
    if (length < 36 || length > 0x10000)
        return 0;
    entries = (length - 36) / 4;

    for (i = 0; i < entries; i++) {
        const u8 *table = (const u8 *)(*(const u32 *)(rsdt + 36 + i * 4));
        if (!table || kstrncmp((const char *)table, "APIC", 4) != 0)
            continue;
        u32 table_len = *(const u32 *)(table + 4);
        if (table_len > 0x10000)
            table_len = 0x10000;
        if (table_len < 44)
            continue;
        lapic_base = *(const u32 *)(table + 36);
        if (!lapic_base)
            lapic_base = 0xFEE00000u;
        u32 off = 44;
        u32 count = 0;
        while (off + 2 <= table_len) {
            u8 type = table[off];
            u8 len = table[off + 1];
            if (len < 2 || (u32)len > table_len - off)
                break;
            if (type == 0 && len >= 8) {
                /* Local APIC entry: flags bit 0 means the core is usable. */
                u32 flags = *(const u32 *)(table + off + 4);
                if (flags & 1)
                    count++;
            }
            off += len;
        }
        if (count > 0)
            cpu_total = count;
        return 1;
    }
    return 0;
}

static int mp_table_count(void)
{
    u32 ebda = (u32)(*(const u16 *)0x040E) << 4;
    u32 bases[2];
    int b;

    bases[0] = ebda;
    bases[1] = 0xF0000;
    for (b = 0; b < 2; b++) {
        u32 start = bases[b];
        u32 end = b == 0 ? start + 1024 : 0x100000;
        u32 addr;
        for (addr = start; addr + 16 <= end; addr += 16) {
            const u8 *p = (const u8 *)addr;
            if (kstrncmp((const char *)p, "_MP_", 4) != 0 || !table_sum(p, 16))
                continue;
            const u8 *config = (const u8 *)(*(const u32 *)(p + 4));
            if (!config || config >= (const u8 *)0x100000u - 0x2Cu ||
                kstrncmp((const char *)config, "PCMP", 4) != 0)
                continue;
            u16 count = *(const u16 *)(config + 0x22);
            u32 lapic = *(const u32 *)(config + 0x24);
            if (lapic)
                lapic_base = lapic;
            if (count > 64)
                count = 64;
            int cpus = 0;
            u32 off = 0x2C;
            u32 i;
            for (i = 0; i < count; i++) {
                const u8 *entry = config + off;
                if ((u32)(entry - config) + 20 > 0x100000u - (u32)config)
                    break;
                if (entry[0] == 0 && (entry[3] & 1))
                    cpus++;
                off += 20;
            }
            if (cpus > 0)
                return cpus;
        }
    }
    return 0;
}

static void lapic_write(u32 reg, u32 value)
{
    *(volatile u32 *)(lapic_base + reg) = value;
}

static u32 lapic_read(u32 reg)
{
    return *(volatile u32 *)(lapic_base + reg);
}

void smp_online_add(void)
{
    __sync_fetch_and_add(&ap_online, 1);
}

static void send_sipi(u32 id, u8 vector)
{
    lapic_write(0x310, id << 24);
    lapic_write(0x300, 0x000C4500u);  /* INIT, assert */
    delay_loops(200000);
    lapic_write(0x300, 0x000C4400u);  /* INIT, deassert */
    delay_loops(200000);
    lapic_write(0x300, 0x000C4600u | vector);
    delay_loops(200000);
    lapic_write(0x300, 0x000C4600u | vector);
    delay_loops(200000);
}

static void copy_ap_trampoline(void)
{
    u8 *dst = (u8 *)BOOT_AP_TRAMPOLINE;
    u8 *src = (u8 *)&ap_tramp_start;
    u32 size = (u32)((u8 *)&ap_tramp_end - src);
    u64 *gdt = (u64 *)0x7340;
    u16 *gdtr = (u16 *)0x7360;

    if (size > 0x300) {
        log_msg("ERROR", "AP trampoline is %u bytes, refusing to copy", size);
        return;
    }
    kmemset(dst, 0, 0x400);
    kmemcpy(dst, src, size);
    gdt[0] = 0;
    gdt[1] = 0x00CF9A000000FFFFull;
    gdt[2] = 0x00CF92000000FFFFull;
    gdtr[0] = 23;
    *(u32 *)(0x7362) = 0x7340;
}

void smp_init(void)
{
    u32 a, b, c, d;
    const u8 *rsdp;
    int found = 0;

    cpu_total = 1;
    ap_online = 0;
    cpuid(1, &a, &b, &c, &d);
    u32 bsp_id = (b >> 24) & 0xFF;

    rsdp = find_rsdp();
    if (rsdp)
        found = apic_id_from_madt(rsdp);
    if (!found) {
        int mp = mp_table_count();
        if (mp > 0) {
            cpu_total = (u32)mp;
            found = 1;
            log_msg("INFO", "ACPI absent, MP table reports %d cores", mp);
        }
    }

    if (!(d & (1u << 9)) || !found || cpu_total <= 1) {
        cpu_total = 1;
        log_msg(found ? "INFO" : "WARN", "running on one core (APIC %s)",
                (d & (1u << 9)) ? "present" : "missing");
        return;
    }
    if (cpu_total > 8)
        cpu_total = 8;

    copy_ap_trampoline();

    /* Enable the BSP Local APIC with the spurious vector mapped by the IDT
     * (0x2F -> IRQ 15). Vector 0xFF would have no gate and fault. */
    lapic_write(0xF0, 0x12F);
    lapic_write(0x80, 0);
    u32 bsp_madt_id = lapic_read(0x20) >> 24;
    (void)bsp_madt_id;
    (void)bsp_id;

    /* Every enabled LAPIC id below the BSP's id would need a full MADT entry
     * list; for the typical 1-8 core target, trying ids 0..cpu_total-1 skips
     * the BSP and is enough. */
    for (u32 id = 0; id < cpu_total + 4; id++) {
        if (id == (lapic_read(0x20) >> 24))
            continue;
        send_sipi(id, 0x07);  /* vector 7 -> physical 0x7000 */
        if (ap_online + 1 >= cpu_total)
            break;
    }

    delay_loops(4000000);
    log_msg("OK", "SMP: %u cores reported, %u AP(s) online", cpu_total, ap_online);
    if (ap_online + 1 < cpu_total)
        cpu_total = ap_online + 1;
}

u32 smp_cpu_count(void)
{
    return cpu_total;
}

u32 smp_core_id(void)
{
    return 0;
}

u32 smp_online(void)
{
    return ap_online;
}
