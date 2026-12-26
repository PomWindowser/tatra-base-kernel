/*
 * entry.S - Kernel entry, descriptor loading, interrupt stubs and the AP stub.
 *
 * Author: PomWindowser, 2026
 */

.section .text.boot, "ax"
.global _start
_start:
    cli
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    movl $_boot_stack_top, %esp

    /* The flat kernel image cannot carry .bss, so zero it here before kmain
     * touches the heap, page directory or task tables. */
    movl $_bss_start, %edi
    movl $_bss_end, %ecx
    subl %edi, %ecx
    xorl %eax, %eax
    cld
    rep stosb

    call kmain
1:
    cli
    hlt
    jmp 1b

.global gdt_load
gdt_load:
    movl 4(%esp), %eax
    lgdt (%eax)
    ljmp $0x08, $1f
1:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    ret

.global tss_load
tss_load:
    movw $0x18, %ax
    ltr %ax
    ret

.global idt_load_ptr
idt_load_ptr:
    movl 4(%esp), %eax
    lidt (%eax)
    ret

/* Restore a task frame built by the scheduler and enter it. The frame layout
 * matches the interrupt stubs: gs, fs, es, ds, pushal registers, vector, error,
 * eip, cs and eflags. Ring 0 frames carry CS=0x08 and DS/ES/FS/GS=0x10, so
 * iret stays in ring 0. Ring 3 frames additionally carry the user ESP and SS
 * above EFLAGS (iret pops EIP, CS, EFLAGS, ESP, SS in that order), with
 * CS=0x23 and SS=0x2B, so iret drops into the task's ring 3 privilege level
 * and the CPU loads the kernel stack from TSS.esp0 on the next interrupt. */
.global sched_enter
sched_enter:
    cli
    movl 4(%esp), %esp
    popl %gs
    popl %fs
    popl %es
    popl %ds
    popal
    addl $8, %esp
    iret

/* int user_call(entry, useresp, u32 *saved_kernel_esp)
 *
 * Saves the kernel callee-saved state, reports the frame address to the
 * syscall side, moves TSS.esp0 below the frame and returns to a Ring 3
 * program through iret. The user program comes back through syscall
 * TAT_SYS_TOOL_EXIT, which calls user_leave() to restore this frame. A timer
 * interrupt taken in Ring 3 therefore builds its interrupt frame below the
 * saved continuation and preemption can move the task away and back without
 * touching it. */
.global user_call
user_call:
    pushal
    pushfl
    movl %esp, %eax         /* saved frame: EFLAGS at 0, EAX at 32 */
    movl 48(%esp), %edx     /* saved_esp pointer */
    movl %eax, (%edx)
    movl 40(%esp), %esi     /* user entry (callee-saved across calls) */
    movl 44(%esp), %edi     /* user stack */
    subl $0x2000, %esp      /* syscall/IRQ stack stays below the frame */
    pushl %eax
    call sched_set_tool_exit
    addl $4, %esp
    leal 0x2000(%esp), %eax /* frame again */
    pushl %eax
    call tss_set_kernel_stack
    addl $4, %esp
    pushl $0x2B             /* user SS */
    pushl %edi              /* user ESP */
    pushl $0x202            /* EFLAGS: IF set, IOPL 0 */
    pushl $0x23             /* user CS */
    pushl %esi              /* user EIP */
    movw $0x2B, %ax         /* user data segments; iret to Ring 3
                             * clears kernel selectors otherwise */
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    iret

/* void user_leave(u32 saved_esp, int result)
 *
 * Restores the frame saved by user_call and returns its pending result. The
 * frame starts at the saved EFLAGS; EAX sits 32 bytes above it in the pushal
 * block, so the result is written there before popal makes it visible. The
 * published exit address is cleared first, through user_leave_hook, so a later
 * fault in Ring 0 can never mistake it for a live user continuation. */
.global user_leave
user_leave:
    movl 4(%esp), %edx      /* saved frame */
    movl 8(%esp), %eax      /* result */
    movl %eax, 32(%edx)     /* saved EAX slot of the pushal block */
    pushl %edx
    call user_leave_hook
    popl %edx
    movw $0x10, %cx         /* restore kernel data segments */
    movw %cx, %ds
    movw %cx, %es
    movw %cx, %fs
    movw %cx, %gs
    movl %edx, %esp
    popfl
    popal
    ret

.section .text, "ax"

.macro ISR_NOERR n
.global isr\n
isr\n:
    pushl $0
    pushl $\n
    jmp isr_common
.endm

.macro ISR_ERR n
.global isr\n
isr\n:
    pushl $\n
    jmp isr_common
.endm

ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR   21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR   29
ISR_ERR   30
ISR_NOERR 31

ISR_NOERR 32
ISR_NOERR 33
ISR_NOERR 34
ISR_NOERR 35
ISR_NOERR 36
ISR_NOERR 37
ISR_NOERR 38
ISR_NOERR 39
ISR_NOERR 40
ISR_NOERR 41
ISR_NOERR 42
ISR_NOERR 43
ISR_NOERR 44
ISR_NOERR 45
ISR_NOERR 46
ISR_NOERR 47
ISR_NOERR 128

isr_common:
    pushal
    pushl %ds
    pushl %es
    pushl %fs
    pushl %gs
    movl %esp, %eax
    pushl %eax
    call interrupt_dispatch
    addl $4, %esp
    movl %eax, %esp
    popl %gs
    popl %fs
    popl %es
    popl %ds
    popal
    addl $8, %esp
    iret

/* AP wake-up stub, copied to 0x7000 before INIT-SIPI-SIPI. It starts in real
 * mode with paging off: all kernel addresses are identity-mapped, so jumping to
 * the absolute ap_entry address is safe once CR0.PE is set. The GDT itself is
 * copied to 0x7340 by smp_init; offsets here are absolute because the copy may
 * not preserve the linked address. */
.section .text.ap, "ax"
.code16
.global ap_tramp_start
ap_tramp_start:
    cli
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw $0x7C00, %sp
    lgdtl 0x7360
    movl %cr0, %eax
    orl $1, %eax
    movl %eax, %cr0
    ljmpl $0x08, $(0x7000 + (ap_tramp_pm - ap_tramp_start))
    .org 0x40
.code32
ap_tramp_pm:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    movl $0x0006F000, %esp
    movl $ap_entry, %eax
    call *%eax
1:
    cli
    hlt
    jmp 1b
.global ap_tramp_end
ap_tramp_end:

.section .rodata
.global isr_stub_table
isr_stub_table:
    .long isr0, isr1, isr2, isr3, isr4, isr5, isr6, isr7
    .long isr8, isr9, isr10, isr11, isr12, isr13, isr14, isr15
    .long isr16, isr17, isr18, isr19, isr20, isr21, isr22, isr23
    .long isr24, isr25, isr26, isr27, isr28, isr29, isr30, isr31
    .long isr32, isr33, isr34, isr35, isr36, isr37, isr38, isr39
    .long isr40, isr41, isr42, isr43, isr44, isr45, isr46, isr47

.section .note.GNU-stack, "", @progbits
