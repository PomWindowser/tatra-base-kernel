/*
 * vbe_tramp.S - Low-memory real-mode VBE INT 0x10 trampoline.
 *
 * Copied to 0x7000 before each call. The kernel is already in 32-bit
 * protected mode with paging on, while VBE BIOS calls only exist in real
 * mode. Everything here has to stay below 64 KiB and use fixed low memory
 * addresses because the blob itself is position-independent.
 *
 * Fixed layout used by vbe.c and this file:
 *   0x2000  enumerated mode list (64 * 20 bytes)
 *   0x4F00  real-mode stack top
 *   0x7000  this code
 *   0x7400  saved GDTR/IDTR/CR0/CR3/ESP/EFLAGS/PIC masks
 *   0x7440  temporary GDT + descriptors
 *   0x7500  request/response block
 *   0x7800  VbeInfoBlock (512 bytes)
 *   0x7A00  ModeInfoBlock (256 bytes)
 *
 * Author: PomWindowser, 2026
 */

.equ VBE_IN_CMD,    0x7500
.equ VBE_IN_W,      0x7504
.equ VBE_IN_H,      0x7508
.equ VBE_IN_BPP,    0x750C
.equ VBE_OUT_STATUS,0x7510
.equ VBE_OUT_AX,    0x7514
.equ VBE_OUT_MODE,  0x7518
.equ VBE_OUT_W,     0x751C
.equ VBE_OUT_H,     0x7520
.equ VBE_OUT_BPP,   0x7524
.equ VBE_OUT_PITCH, 0x7528
.equ VBE_OUT_PHYS,  0x752C
.equ VBE_OUT_COUNT, 0x7530

.equ SAVED_GDTR,    0x7400
.equ SAVED_IDTR,    0x7408
.equ SAVED_CR0,     0x7410
.equ SAVED_CR3,     0x7414
.equ SAVED_ESP,     0x7418
.equ SAVED_EFLAGS,  0x741C
.equ SAVED_PIC1,    0x7420
.equ SAVED_PIC2,    0x7421

.equ TRAMP_GDT,     0x7440
.equ TRAMP_GDTR,    0x7470
.equ TRAMP_IDTR,    0x7478
.equ LIST_OFF,      0x7480
.equ LIST_SEG,      0x7482
.equ CUR_MODE,      0x7484
.equ LIST_OUT,      0x7488

.equ VBE_INFO,      0x7800
.equ VBE_MODEINFO,  0x7A00
.equ MODE_LIST,     0x2000

.macro RESET_SEGS
    pushw %ax
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    popw %ax
.endm

.section .text.vbe, "ax"
.code32
.global vbe_tramp_start
.global vbe_tramp_end
vbe_tramp_start:
    /* Preserve caller state before touching any descriptors or CRs. */
    pushfl
    popl %eax
    movl %eax, SAVED_EFLAGS
    cli
    pushl %ebp
    pushl %ebx
    pushl %esi
    pushl %edi
    movl %esp, SAVED_ESP
    cld

    sgdt SAVED_GDTR
    sidt SAVED_IDTR
    movl %cr0, %eax
    movl %eax, SAVED_CR0
    movl %cr3, %eax
    movl %eax, SAVED_CR3
    inb $0x21, %al
    movb %al, SAVED_PIC1
    inb $0xA1, %al
    movb %al, SAVED_PIC2
    movb $0xFF, %al
    outb %al, $0x21
    outb %al, $0xA1

    /* 32-bit flat code/data stay at 0x08/0x10; 0x18/0x20 are 16-bit
     * flat selectors for the protected-mode stepping stone. */
    movl $0, 0x7440
    movl $0, 0x7444
    movl $0x0000FFFF, 0x7448
    movl $0x00CF9A00, 0x744C
    movl $0x0000FFFF, 0x7450
    movl $0x00CF9200, 0x7454
    movl $0x0000FFFF, 0x7458
    movl $0x00009A00, 0x745C
    movl $0x0000FFFF, 0x7460
    movl $0x00009200, 0x7464
    movw $39, TRAMP_GDTR
    movl $TRAMP_GDT, TRAMP_GDTR + 2
    movw $0x03FF, TRAMP_IDTR
    movl $0, TRAMP_IDTR + 2

    lgdtl TRAMP_GDTR
    .byte 0xEA
    .long 0x7000 + (vbe_pm16 - vbe_tramp_start)
    .word 0x18

.code16
vbe_pm16:
    movw $0x20, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    /* Kill paging first, then protected mode. Both bits go together in
     * the final write so the CPU never sits in an illegal combination. */
    movl %cr0, %eax
    andl $0x7FFFFFFE, %eax
    movl %eax, %cr0

    /* Flush the pipeline with a real-mode far jump. */
    .byte 0xEA
    .word 0x7000 + (vbe_rm - vbe_tramp_start)
    .word 0x0000

vbe_rm:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    movw $0x4F00, %sp
    lidtl TRAMP_IDTR

    /* Ask for VBE 2.0 info so VideoModePtr is a real far pointer. */
    movw $VBE_INFO, %di
    movl $0x32454256, %eax
    movl %eax, (%di)
    movw $0x4F00, %ax
    int $0x10
    pushw %ax
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    popw %ax
    cmpw $0x004F, %ax
    je vbe_4f00_ok
    movw %ax, VBE_OUT_AX
    movl $2, VBE_OUT_STATUS
    jmp vbe_done

vbe_4f00_ok:
    movw VBE_INFO + 0x0E, %ax
    movw %ax, LIST_OFF
    movw VBE_INFO + 0x10, %ax
    movw %ax, LIST_SEG
    orw LIST_OFF, %ax
    jnz vbe_cmd_check
    movl $4, VBE_OUT_STATUS
    jmp vbe_done

vbe_cmd_check:
    movl $0, VBE_OUT_COUNT
    cmpl $0, VBE_IN_CMD
    jne vbe_list

    /* SET: scan every mode and look for the exact 32bpp LFB mode. */
    movl $1, VBE_OUT_STATUS
set_scan:
    movw LIST_SEG, %ax
    movw %ax, %fs
    movw LIST_OFF, %si
    movw %fs:(%si), %cx
    cmpw $0xFFFF, %cx
    je vbe_done
    movw %cx, CUR_MODE

    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw $VBE_MODEINFO, %di
    movw $0x4F01, %ax
    int $0x10
    RESET_SEGS
    cmpw $0x004F, %ax
    jne set_next

    testw $0x0081, VBE_MODEINFO
    jz set_next
    cmpb $32, VBE_MODEINFO + 0x19
    jne set_next
    movzwl VBE_MODEINFO + 0x12, %eax
    cmpl VBE_IN_W, %eax
    jne set_next
    movzwl VBE_MODEINFO + 0x14, %eax
    cmpl VBE_IN_H, %eax
    jne set_next
    cmpl $32, VBE_IN_BPP
    jne set_next
    movzwl VBE_MODEINFO + 0x10, %eax
    testl %eax, %eax
    jz set_next
    movl VBE_IN_W, %edx
    shll $2, %edx
    cmpl %edx, %eax
    jb set_next
    movl VBE_MODEINFO + 0x28, %edx
    testl %edx, %edx
    jz set_next
    movl VBE_IN_H, %ecx
    mull %ecx
    testl %edx, %edx
    jnz set_next
    movl VBE_MODEINFO + 0x28, %esi
    addl %eax, %esi
    jc set_next
    movl VBE_MODEINFO + 0x28, %eax
    testl %eax, %eax
    jz set_next

    movzwl CUR_MODE, %eax
    movl %eax, VBE_OUT_MODE
    movl VBE_IN_W, %eax
    movl %eax, VBE_OUT_W
    movl VBE_IN_H, %eax
    movl %eax, VBE_OUT_H
    movl $32, VBE_OUT_BPP
    movzwl VBE_MODEINFO + 0x10, %eax
    movl %eax, VBE_OUT_PITCH
    movl VBE_MODEINFO + 0x28, %eax
    movl %eax, VBE_OUT_PHYS

    movw CUR_MODE, %cx
    orw $0x4000, %cx
    movw %cx, %bx
    movw $0x4F02, %ax
    int $0x10
    RESET_SEGS
    cmpw $0x004F, %ax
    je set_ok
    movw %ax, VBE_OUT_AX
    movl $3, VBE_OUT_STATUS
    jmp vbe_done
set_ok:
    movl $0, VBE_OUT_STATUS
    jmp vbe_done

vbe_list:
    movw $MODE_LIST, %ax
    movw %ax, LIST_OUT
list_scan:
    movw LIST_SEG, %ax
    movw %ax, %fs
    movw LIST_OFF, %si
    movw %fs:(%si), %cx
    cmpw $0xFFFF, %cx
    je list_done
    movw %cx, CUR_MODE

    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw $VBE_MODEINFO, %di
    movw $0x4F01, %ax
    int $0x10
    RESET_SEGS
    cmpw $0x004F, %ax
    jne list_next

    testw $0x0081, VBE_MODEINFO
    jz list_next
    cmpb $32, VBE_MODEINFO + 0x19
    jne list_next
    movzwl VBE_MODEINFO + 0x12, %eax
    testl %eax, %eax
    jz list_next
    movzwl VBE_MODEINFO + 0x14, %eax
    testl %eax, %eax
    jz list_next
    movzwl VBE_MODEINFO + 0x10, %eax
    testl %eax, %eax
    jz list_next
    movl %eax, %ebx
    movzwl VBE_MODEINFO + 0x12, %edx
    shll $2, %edx
    cmpl %edx, %ebx
    jb list_next
    movl VBE_MODEINFO + 0x28, %edx
    testl %edx, %edx
    jz list_next

    movw LIST_OUT, %di
    movzwl CUR_MODE, %eax
    movl %eax, 0(%di)
    movzwl VBE_MODEINFO + 0x12, %eax
    movl %eax, 4(%di)
    movzwl VBE_MODEINFO + 0x14, %eax
    movl %eax, 8(%di)
    movl $32, 12(%di)
    movzwl VBE_MODEINFO + 0x10, %eax
    movl %eax, 16(%di)
    addw $20, LIST_OUT
    addl $1, VBE_OUT_COUNT
    cmpl $64, VBE_OUT_COUNT
    jae list_done

list_next:
    addw $2, LIST_OFF
    jnc list_advance
    addw $0x1000, LIST_SEG
list_advance:
    jmp list_scan

list_done:
    movl $0, VBE_OUT_STATUS
    jmp vbe_done

set_next:
    addw $2, LIST_OFF
    jnc set_advance
    addw $0x1000, LIST_SEG
set_advance:
    jmp set_scan

vbe_done:
    cli
    /* Restore the original kernel GDT before turning protected mode back on. */
    lgdtl SAVED_GDTR
    movl %cr0, %eax
    orl $1, %eax
    movl %eax, %cr0
    .byte 0x66, 0xEA
    .long 0x7000 + (vbe_pm32 - vbe_tramp_start)
    .word 0x08

.code32
vbe_pm32:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    movl SAVED_ESP, %esp
    lidt SAVED_IDTR
    movl SAVED_CR3, %eax
    movl %eax, %cr3
    movl SAVED_CR0, %eax
    movl %eax, %cr0

    movb SAVED_PIC1, %al
    outb %al, $0x21
    movb SAVED_PIC2, %al
    outb %al, $0xA1

    popl %edi
    popl %esi
    popl %ebx
    popl %ebp
    movl SAVED_EFLAGS, %eax
    pushl %eax
    popfl
    sti
    ret

vbe_tramp_end:
