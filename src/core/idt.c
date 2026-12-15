/*
 * idt.c - Interrupt descriptor table and the C side of every entry stub.
 *
 * Exceptions are fatal because a corrupted kernel has no safe recovery point;
 * the breakpoint vector is the exception, advanced past the int3 byte so the
 * recoverable panic screen can return. Hardware interrupts are forwarded to
 * irq.c, and the timer decides whether the scheduler gets a new stack.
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

void idt_init(void)
{
    u32 *stubs = (u32 *)isr_stub_table;
    int i;

    kmemset(idt, 0, sizeof(idt));
    for (i = 0; i < 48; i++) {
        u32 base = stubs[i];
        idt[i].offset_low = (u16)(base & 0xFFFF);
        idt[i].offset_high = (u16)((base >> 16) & 0xFFFF);
        idt[i].selector = 0x08;
        idt[i].zero = 0;
        idt[i].type = 0x8E;  /* present, DPL 0, 32-bit interrupt gate */
    }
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
        /* int3 leaves eip on the instruction itself; skip it so a recoverable
         * breakpoint does not fire again on the way out. */
        r->eip++;
        kernel_panic("breakpoint (int3)", 1);
        return;
    }
    panic_with_frame(r, exception_name(r->vec));
}

u32 interrupt_dispatch(struct regs *r)
{
    if (r->vec < 32) {
        exception_handler(r);
        return (u32)r;
    }
    if (r->vec < 48)
        irq_dispatch(r->vec - 32, r);
    return schedule_from_irq(r);
}
