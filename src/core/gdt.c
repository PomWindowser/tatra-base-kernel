/*
 * gdt.c - Flat kernel segments, Ring 3 segments and the task state segment.
 *
 * Selector map: 0x08 kernel code (DPL 0), 0x10 kernel data (DPL 0), 0x18 TSS,
 * 0x23 Ring 3 code (DPL 3), 0x2B Ring 3 data (DPL 3). Ring 3 tools reach the
 * kernel only through the DPL 3 interrupt gate at vector 0x80.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

struct gdt_entry {
    u16 limit_low;
    u16 base_low;
    u8 base_middle;
    u8 access;
    u8 granularity;
    u8 base_high;
} __attribute__((packed));

struct gdt_pointer {
    u16 limit;
    u32 base;
} __attribute__((packed));

struct tss_entry {
    u32 prev;
    u32 esp0;
    u32 ss0;
    u32 esp1;
    u32 ss1;
    u32 esp2;
    u32 ss2;
    u32 cr3;
    u32 eip;
    u32 eflags;
    u32 eax;
    u32 ecx;
    u32 edx;
    u32 ebx;
    u32 esp;
    u32 ebp;
    u32 esi;
    u32 edi;
    u32 es;
    u32 cs;
    u32 ss;
    u32 ds;
    u32 fs;
    u32 gs;
    u32 ldt;
    u16 trap;
    u16 iomap_base;
} __attribute__((packed));

extern u8 _boot_stack_top[];

static struct gdt_entry gdt[6];
static struct gdt_pointer gdtr;
static struct tss_entry tss;

static void gdt_set(int index, u32 base, u32 limit, u8 access, u8 granularity)
{
    gdt[index].base_low = (u16)(base & 0xFFFF);
    gdt[index].base_middle = (u8)((base >> 16) & 0xFF);
    gdt[index].base_high = (u8)((base >> 24) & 0xFF);
    gdt[index].limit_low = (u16)(limit & 0xFFFF);
    gdt[index].granularity = (u8)(((limit >> 16) & 0x0F) | (granularity & 0xF0));
    gdt[index].access = access;
}

void gdt_init(void)
{
    kmemset(&tss, 0, sizeof(tss));
    tss.ss0 = SEL_KDATA;
    tss.esp0 = (u32)_boot_stack_top;
    tss.iomap_base = (u16)sizeof(tss);

    gdt_set(0, 0, 0, 0, 0);
    gdt_set(1, 0, 0xFFFFF, 0x9A, 0xC0);  /* Ring 0 code, selector 0x08 */
    gdt_set(2, 0, 0xFFFFF, 0x92, 0xC0);  /* Ring 0 data, selector 0x10 */
    gdt_set(3, (u32)&tss, sizeof(tss) - 1, 0x89, 0x00); /* TSS, selector 0x18 */
    gdt_set(4, 0, 0xFFFFF, 0xFA, 0xC0);  /* Ring 3 code, selector 0x23 */
    gdt_set(5, 0, 0xFFFFF, 0xF2, 0xC0);  /* Ring 3 data, selector 0x2B */

    gdtr.limit = (u16)(sizeof(gdt) - 1);
    gdtr.base = (u32)gdt;

    gdt_load(&gdtr);
    tss_load();
}

void tss_set_kernel_stack(u32 top)
{
    tss.esp0 = top;
}
