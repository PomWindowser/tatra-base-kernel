/*
 * boot_sector.S - 512-byte BIOS stage 1.
 *
 * Everything that has to survive inside the first sector lives before .org 510:
 * the CHS/LBA reader, its retry counters and the boot drive byte. Stage 1 loads
 * stage-2 (C:/boot/tboot.tat), the kernel and the read-only system archive one
 * sector at a time so no INT 13h transfer can cross a 64 KiB DMA boundary, then
 * jumps to stage 2 at 0x7E00.
 *
 * Author: PomWindowser, 2026
 */

#ifndef KERNEL_SECTORS
#define KERNEL_SECTORS 200
#endif
#ifndef ARCHIVE_SECTORS
#define ARCHIVE_SECTORS 100
#endif

#define STAGE2_SECTORS 16
#define STAGE2_LBA     1
#define KERNEL_LBA     (STAGE2_LBA + STAGE2_SECTORS)
#define ARCHIVE_LBA    (KERNEL_LBA + KERNEL_SECTORS)

.code16
.section .boot, "ax"
.global boot_start
boot_start:
    cli
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw $0x7C00, %sp
    sti
    movb %dl, boot_drive

    movw $STAGE2_LBA, cur_lba
    movw $0x07E0, cur_seg
    movw $STAGE2_SECTORS, rem_sectors
    call load_run

    movw $KERNEL_LBA, cur_lba
    movw $0x1000, cur_seg
    movw $KERNEL_SECTORS, rem_sectors
    call load_run

    movw $ARCHIVE_LBA, cur_lba
    movw $(0x1000 + KERNEL_SECTORS * 32), cur_seg
    movw $ARCHIVE_SECTORS, rem_sectors
    call load_run

    inb $0x92, %al
    orb $0x02, %al
    outb %al, $0x92

    movb boot_drive, %dl
    ljmp $0x0000, $0x7E00

boot_drive:   .byte 0
retries:      .word 0
cur_lba:      .word 0
cur_seg:      .word 0
rem_sectors:  .word 0
err_msg:      .asciz "Tatra: disk read error"

load_run:
run_loop:
    cmpw $0, rem_sectors
    je run_done
    call read_one_sector
    incw cur_lba
    addw $0x0020, cur_seg
    decw rem_sectors
    jmp run_loop
run_done:
    ret

read_one_sector:
    movw $3, retries
retry_read:
    cmpb $0x80, boot_drive
    jae read_lba

    /* Floppy CHS: 18 sectors per track, 2 heads. */
    movw cur_lba, %ax
    xorw %dx, %dx
    movw $18, %cx
    divw %cx
    movw %dx, %cx
    incw %cx
    movw %ax, %dx
    andw $1, %dx
    movb %dl, %dh
    shrw $1, %ax
    movb %al, %ch
    movb boot_drive, %dl
    movw cur_seg, %es
    xorw %bx, %bx
    movw $0x0201, %ax
    int $0x13
    jnc read_ok
    jmp read_retry

read_lba:
    movw $dap, %si
    movw cur_seg, %ax
    movw %ax, dap_seg
    movw cur_lba, %ax
    movw %ax, dap_lba
    movb boot_drive, %dl
    movb $0x42, %ah
    int $0x13
    jnc read_ok

read_retry:
    xorw %ax, %ax
    movb boot_drive, %dl
    int $0x13
    decw retries
    jnz retry_read

    movw $err_msg, %si
print_err:
    lodsb
    testb %al, %al
    jz halt_16
    movb $0x0E, %ah
    int $0x10
    jmp print_err
halt_16:
    cli
    hlt
    jmp halt_16
read_ok:
    ret

.align 4
dap:
    .byte 16
    .byte 0
    .word 1
    .word 0
dap_seg:
    .word 0
dap_lba:
    .long 0
    .long 0

.org 510
.word 0xAA55

.section .note.GNU-stack, "", @progbits
