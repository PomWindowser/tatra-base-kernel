/*
 * boot_sector.S - 512-byte BIOS stage 1 for the FAT32 disk and setup floppy.
 *
 * Stage 1 knows nothing about the kernel, the filesystem or the boot-config
 * contents. It copies itself to 0x0600 for the installer, reads the first
 * sector of stage 2, and reads the stage-2 sector count from the stage-2
 * header (".word" at offset 4). Everything else - the MBR partition table,
 * the FAT32 BPB fields, the paths, the kernel and the recovery volume - is
 * discovered by stage 2 from disk at run time.
 *
 * Author: PomWindowser, 2026
 */

#define FLOPPY_STAGE2_LBA  1
#define STAGE2_RESERVED_OFFSET 8
#define STAGE2_SIG         0x3254      /* "T2" in the header */
#define STAGE2_MAX_SECTORS 120         /* stage 2 stays below conventional memory */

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

    /* Keep an untouched copy below the stage2 load area.  Stage 2 can grow
     * beyond the old 16-sector window, so this must not overlap its image. */
    movw $0x0600, %di
    movw $0x7C00, %si
    movw $256, %cx
    cld
    rep movsw

    /* Hard disks keep stage 2 inside the C: FAT32 reserved sectors. Floppies
     * have no partition table and keep the raw layout. */
    movl $FLOPPY_STAGE2_LBA, %eax
    cmpb $0x80, boot_drive
    jb stage2_lba_ready
    movw $0x7DBE, %si
    movw $4, %cx
scan_mbr:
    movb 4(%si), %al
    cmpb $0x0C, %al
    je mbr_part_found
    cmpb $0x0B, %al
    je mbr_part_found
    addw $16, %si
    loop scan_mbr
    jmp halt_16
mbr_part_found:
    movl 8(%si), %eax
    addl $STAGE2_RESERVED_OFFSET, %eax
stage2_lba_ready:
    movl %eax, cur_lba

    /* First stage-2 sector into 0x7E00. */
    movw $0x07E0, cur_seg
    movw $1, rem_sectors
    call load_run

    /* Header: EB xx "T2" <sectors>. The count covers the rest of the image. */
    cmpw $STAGE2_SIG, 0x7E02
    jne halt_16
    movw 0x7E04, %ax
    testw %ax, %ax
    jz halt_16
    cmpw $STAGE2_MAX_SECTORS, %ax
    ja halt_16

    movw %ax, rem_sectors
    movw $0x0800, cur_seg
    call load_run

    inb $0x92, %al
    orb $0x02, %al
    outb %al, $0x92

    movb boot_drive, %dl
    ljmp $0x0000, $0x7E00

boot_drive:   .byte 0
retries:      .word 0
cur_lba:      .long 0
cur_seg:      .word 0
rem_sectors:  .word 0
err_msg:      .asciz "Tatra: disk read error"

load_run:
run_loop:
    cmpw $0, rem_sectors
    je run_done
    call read_one_sector
    incl cur_lba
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
    movl cur_lba, %eax
    movl %eax, dap_lba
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

.org 446
.space 64
.word 0xAA55

.section .note.GNU-stack, "", @progbits
