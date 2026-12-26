/*
 * idt.c - Interrupt descriptor table and the C side of every entry stub.
 *
 * Vectors 0..47 are exceptions and legacy PIC IRQs. Vector 0x80 is the Ring 3
 * syscall gate: present, DPL 3, 32-bit interrupt gate so IF is cleared on
 * entry and user code cannot forge kernel flags. The syscall dispatcher saves
 * nothing itself; the assembly stub has already built struct regs on the
 * task's kernel stack (switched through TSS.esp0 by the CPU).
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

struct idt_entry {
    u16 offset_low;
    u16 selector;
    u8 zero;
    u8 type;
    u16 offset_high;
} __attribute__((packed));

struct idt_pointer {
    u16 limit;
    u32 base;
} __attribute__((packed));

static struct idt_entry idt[256];
static struct idt_pointer idtr;

extern void isr128(void);

static void idt_set_gate(int index, u32 base, u16 selector, u8 type)
{
    idt[index].offset_low = (u16)(base & 0xFFFF);
    idt[index].offset_high = (u16)((base >> 16) & 0xFFFF);
    idt[index].selector = selector;
    idt[index].zero = 0;
    idt[index].type = type;
}

void idt_init(void)
{
    u32 *stubs = (u32 *)isr_stub_table;
    int i;

    kmemset(idt, 0, sizeof(idt));
    for (i = 0; i < 48; i++)
        idt_set_gate(i, stubs[i], SEL_KCODE, 0x8E);
    idt_set_gate(0x80, (u32)isr128, SEL_KCODE, 0xEE); /* DPL 3 syscall gate */
    idtr.limit = (u16)(sizeof(idt) - 1);
    idtr.base = (u32)idt;
    idt_load_ptr(&idtr);
}

static const char *exception_name(u32 vec)
{
    static const char *names[32] = {
        "divide error", "debug", "NMI", "breakpoint", "overflow", "bound range",
        "invalid opcode", "no coprocessor", "double fault", "coprocessor overrun",
        "invalid TSS", "segment not present", "stack fault", "general protection",
        "page fault", "reserved", "x87 fault", "alignment check", "machine check",
        "SIMD fault", "virtualisation", "control protection", "reserved", "reserved",
        "reserved", "reserved", "reserved", "reserved", "hypervisor injection",
        "VMM communication", "security", "reserved"
    };
    return names[vec & 31];
}

static void exception_handler(struct regs *r)
{
    if (r->vec == 3) {
        r->eip++;
        kernel_panic("breakpoint (int3)", 1);
        return;
    }
    panic_with_frame(r, exception_name(r->vec));
}

u32 interrupt_dispatch(struct regs *r)
{
    if (r->vec == 0x80) {
        syscall_dispatch(r);
        return schedule_from_irq(r);
    }
    if (r->vec < 32) {
        exception_handler(r);
        return (u32)r;
    }
    if (r->vec < 48)
        irq_dispatch(r->vec - 32, r);
    return schedule_from_irq(r);
}
