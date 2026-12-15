/*
 * tboot.S - Stage 2: E820, VBE 32bpp LFB mode selection, protected mode and
 * the final kernel/archive copies.
 *
 * Stage 1 has already placed stage-2 at 0x7E00, the kernel at 0x10000 and the
 * archive immediately above it. This code owns the boot contract at 0x5000 and
 * performs the only two moves that need 32-bit addressing: the archive goes to
 * 2 MiB and the kernel goes to its linked address 1 MiB. It is packaged as
 * C:/boot/tboot.tat inside the image.
 *
 * Author: PomWindowser, 2026
 */

#ifndef KERNEL_SECTORS
#define KERNEL_SECTORS 200
#endif
#ifndef ARCHIVE_SECTORS
#define ARCHIVE_SECTORS 100
#endif
/* Exact file size, not the padded sector count: the kernel reports the size of
 * C:/sys/krnl.tat from the boot contract. */
#ifndef KERNEL_SIZE
#define KERNEL_SIZE (KERNEL_SECTORS * 512)
#endif

#define STAGE2_SECTORS 16

.macro TBOOT_RESET_SEGS
    pushw %ax
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    popw %ax
.endm

.code16
.section .text, "ax"
.global stage2_start
stage2_start:
    cli
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw $0x7B00, %sp
    sti
    movb %dl, boot_drive

    /* Clear the boot contract, E820 table, VBE scratch and mode table. */
    movw $0x5000, %di
    movw $0x1400, %cx
    xorw %ax, %ax
    rep stosw

    movl $0x52544154, 0x5000
    movl $1, 0x5004
    movl $0x00006000, 0x501C
    movl $0x00100000, 0x5024
    movl $KERNEL_SIZE, 0x5028
    movb boot_drive, %al
    movzbl %al, %eax
    movl %eax, 0x502C
    movl $0x00006800, 0x5034
    movl $(STAGE2_SECTORS * 512), 0x503C

    /* The archive length comes from its own header, not a build constant.
     * Stage 1 left the archive at segment (0x1000 + kernel sectors * 32), so
     * read total (offset 16) through that segment: a real-mode 16-bit offset
     * reaches the whole staged file, while a 32-bit linear offset would wrap
     * inside the 64 KiB segment limit. */
    movw $(0x1000 + KERNEL_SECTORS * 32), %ax
    movw %ax, %ds
    movl 0x10, %eax
    addl $511, %eax
    andl $0xFFFFFE00, %eax
    movl %eax, 0x5040
    xorw %ax, %ax
    movw %ax, %ds

    /* E820: 24-byte entries at 0x6000, at most 32 of them. */
    movw $0x6000, %di
    xorl %ebx, %ebx
    xorw %bp, %bp
e820_loop:
    movl $0xE820, %eax
    movl $24, %ecx
    movl $0x534D4150, %edx
    int $0x15
    jc e820_done
    cmpl $0x534D4150, %eax
    jne e820_done
    incw %bp
    cmpw $32, %bp
    jae e820_done
    addw $24, %di
    testl %ebx, %ebx
    jnz e820_loop
e820_done:
    movw %bp, 0x5020

    /* VBE: ask for the controller mode list and pick a 32bpp linear
     * framebuffer mode ourselves instead of trusting a fixed mode number. */
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw $0x7000, %di
    movl $0x32454256, (%di)
    movw $0x4F00, %ax
    int $0x10
    TBOOT_RESET_SEGS
    cmpw $0x004F, %ax
    jne vbe_done

    movw 0x700E, %ax
    movw %ax, 0x6A20
    movw 0x7010, %ax
    movw %ax, 0x6A22
    orw 0x6A20, %ax
    jz vbe_done
    movw $0, 0x6A00
    movw $0, 0x6A02

vbe_scan:
    movw 0x6A22, %ax
    movw %ax, %fs
    movw 0x6A20, %si
    movw %fs:(%si), %cx
    cmpw $0xFFFF, %cx
    je vbe_pick
    movw %cx, 0x6A24

    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw $0x7200, %di
    movw $0x4F01, %ax
    int $0x10
    TBOOT_RESET_SEGS
    cmpw $0x004F, %ax
    jne vbe_next
    testw $0x0081, 0x7200
    jz vbe_next
    cmpb $32, 0x7219
    jne vbe_next
    movzwl 0x7212, %eax
    cmpl $640, %eax
    jb vbe_next
    movzwl 0x7214, %eax
    cmpl $480, %eax
    jb vbe_next
    movzwl 0x7210, %eax
    testl %eax, %eax
    jz vbe_next
    movl %eax, %ebx
    movzwl 0x7212, %edx
    shll $2, %edx
    cmpl %edx, %ebx
    jb vbe_next
    movl 0x7228, %edx
    testl %edx, %edx
    jz vbe_next
    movzwl 0x7214, %ecx
    mull %ecx
    testl %edx, %edx
    jnz vbe_next
    movl 0x7228, %esi
    addl %eax, %esi
    jc vbe_next

    movw $1, %dx
    cmpw $1024, 0x7212
    jne vbe_score_800
    cmpw $768, 0x7214
    jne vbe_score_800
    movw $3, %dx
    jmp vbe_score_done
vbe_score_800:
    cmpw $800, 0x7212
    jne vbe_score_done
    cmpw $600, 0x7214
    jne vbe_score_done
    movw $2, %dx
vbe_score_done:
    cmpw 0x6A02, %dx
    jbe vbe_next
    movw %dx, 0x6A02
    movw 0x6A24, %ax
    movw %ax, 0x6A00
    movzwl 0x7212, %eax
    movw %ax, 0x6A04
    movzwl 0x7214, %eax
    movw %ax, 0x6A06
    movzwl 0x7210, %eax
    movw %ax, 0x6A08
    movl 0x7228, %eax
    movl %eax, 0x6A0A
vbe_next:
    addw $2, 0x6A20
    jnc vbe_scan
    addw $0x1000, 0x6A22
    jmp vbe_scan

vbe_pick:
    cmpw $0, 0x6A02
    je vbe_done
    movw 0x6A00, %cx
    orw $0x4000, %cx
    movw %cx, %bx
    movw $0x4F02, %ax
    int $0x10
    TBOOT_RESET_SEGS
    cmpw $0x004F, %ax
    jne vbe_done

    movl 0x6A0A, %eax
    movl %eax, 0x5008
    movzwl 0x6A08, %eax
    movl %eax, 0x500C
    movzwl 0x6A04, %eax
    movl %eax, 0x5010
    movzwl 0x6A06, %eax
    movl %eax, 0x5014
    movl $32, 0x5018
    movl $1, 0x5030
    movzwl 0x6A00, %eax
    movl %eax, 0x5038

    movw 0x6A00, %ax
    movw %ax, 0x6800
    movw $32, 0x6802
    movzwl 0x6A04, %eax
    movl %eax, 0x6804
    movzwl 0x6A06, %eax
    movl %eax, 0x6808
    movzwl 0x6A08, %eax
    movl %eax, 0x680C
    movl 0x6A0A, %eax
    movl %eax, 0x6810
    movl $0, 0x6814

vbe_done:
    cli
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    lgdtl gdtr

    movl %cr0, %eax
    orl $1, %eax
    movl %eax, %cr0
    ljmpl $0x08, $stage2_pm

.align 8
gdt:
    .quad 0x0000000000000000
    .quad 0x00CF9A000000FFFF
    .quad 0x00CF92000000FFFF
gdtr:
    .word gdtr - gdt - 1
    .long gdt

.code32
stage2_pm:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    movl $0x00090000, %esp

    /* Archive first: its staged source sits above the kernel source, so
     * moving it first cannot destroy the kernel image we still need. */
    movl $0x00200000, %edi
    movl $(0x1000 + KERNEL_SECTORS * 32), %eax
    shll $4, %eax
    movl %eax, %esi
    movl 16(%esi), %ecx
    addl $3, %ecx
    shrl $2, %ecx
    cld
    rep movsl

    movl $0x00100000, %edi
    movl $0x00010000, %esi
    movl $(KERNEL_SECTORS * 128), %ecx
    rep movsl
    movl $0x00100000, %eax
    jmp *%eax

boot_drive: .byte 0

.section .note.GNU-stack, "", @progbits
