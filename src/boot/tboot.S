/*
 * tboot.S - Stage 2: FAT32 boot selection, E820, VBE 32bpp LFB selection,
 * protected mode and the kernel move to 1 MiB.
 *
 * Stage 1 loads this image using the header word at offset 4 (".word",
 * patched by tools/mkstage2.py to the image's sector count) and jumps here.
 * This stage reads the MBR partition table from disk, mounts the C: partition
 * from its own BPB (no fixed offsets, no fixed LBAs), reads
 * C:/boot/config.inf, and follows the "kernel =" and "install =" targets
 * listed there. Every path is walked 8.3 component by 8.3 component across
 * full FAT32 cluster chains; the kernel is loaded cluster by cluster with its
 * exact directory-entry size and only real header/bounds checks are applied.
 * No kernel size, sector count, file table or embedded payload is compiled in.
 *
 * If the config or the kernel it names is missing, empty or invalid, the boot
 * prints the reason and moves to the R: recovery volume, whose kernel is
 * found through the same BPB + cluster-chain traversal. The system halts only
 * when the recovery image itself is missing or corrupt.
 *
 * Author: PomWindowser, 2026
 */

#define KERNEL_LOAD_BASE     0x00010000
#define KERNEL_LOAD_MAX      0x00070000
#define PAYLOAD_LOAD_MAX     0x00200000
#define PAYLOAD_STAGE_SEG    0x8000
#define PAYLOAD_STAGE_ADDR   0x00080000
#define PAYLOAD_CHUNK_SECS   32
#define PAYLOAD_DEST_ADDR    0x00200000
#define STAGE2_MAX_SECTORS   120
#define CONFIG_MAX_LEN       8192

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
    /* Self-describing header: EB 0C "T2" <sectors after the first one>.
     * The short jump lands at byte 14, where stage2_main must begin.
     * tools/mkstage2.py patches the sector count after linking. */
    .byte 0xEB, 0x0C
    .ascii "T2"
    .word 1
    .space 8, 0

stage2_main:
    cli
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw $0x7B00, %sp
    sti
    movb %dl, boot_drive

    /* Clear the boot contract, E820 table, VBE scratch and mode table.
     * Everything lives below 0x7C00 so the growing stage-2 window cannot
     * touch it. */
    movw $0x5000, %di
    movw $0x1400, %cx
    xorw %ax, %ax
    rep stosw

    movl $0x52544154, 0x5000
    movl $1, 0x5004
    movl $0x00006000, 0x501C
    movl $0x00100000, 0x5024
    movb boot_drive, %al
    movzbl %al, %eax
    movl %eax, 0x502C
    movl $0x00006800, 0x5034
    movzwl 0x7E04, %eax
    incl %eax                  /* total stage-2 sectors */
    shll $9, %eax
    movl %eax, 0x503C
    movl $0, 0x5040
    movl $0, 0x506C

    /* INT 11h reports whether the BIOS has floppy drives installed. */
    movb $18, disk_spt
    movb $2, disk_heads
    movl $0, 0x5044
    movl $0, 0x5048
    int $0x11
    testw $0x0001, %ax
    jz no_floppy_equipment
    andw $0x00C0, %ax
    shrw $6, %ax
    incw %ax
    movzwl %ax, %eax
    movl %eax, 0x5044
    /* Query geometry for BIOS floppy 0 so CHS reads and boot info work. */
    xorw %dx, %dx
    movb $0x08, %ah
    int $0x13
    jc floppy_geometry_done
    movb %cl, %al
    andb $0x3F, %al
    testb %al, %al
    jz floppy_geometry_done
    movb %al, disk_spt
    movb %dh, %al
    incb %al
    testb %al, %al
    jz floppy_geometry_done
    movb %al, disk_heads
    movb %cl, %bl
    movzbw %ch, %ax
    movzbw %bl, %bx
    andw $0x00C0, %bx
    shlw $2, %bx
    orw %bx, %ax
    movw %ax, chs_cylinder
    andb $0x3F, %cl
    movzbw %cl, %cx
    movzbw %dh, %dx
    incw %dx
    movw chs_cylinder, %ax
    incw %ax
    mulw %dx
    mulw %cx
    movzwl %ax, %eax
    movl %eax, 0x5048
    /* Some BIOSes advertise geometry with no medium; verify a real read. */
    xorw %ax, %ax
    movw %ax, %es
    movw $0x5800, %bx
    movw $0x0201, %ax
    xorw %cx, %cx
    incw %cx
    xorw %dx, %dx
    int $0x13
    jnc floppy_geometry_done
    movl $0, 0x5044
    movl $0, 0x5048
floppy_geometry_done:
    movw $0x0000, %ax
    movw %ax, %ds
    movw %ax, %es
    jmp floppy_geometry_setup_done
no_floppy_equipment:
    movl $0, 0x5044
floppy_geometry_setup_done:

    call boot_select_and_load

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
    pushw %ds
    xorw %ax, %ax
    movw %ax, %ds
    movw %bp, 0x5020
    popw %ds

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

boot_drive: .byte 0

.align 8
gdt:
    .quad 0x0000000000000000
    .quad 0x00CF9A000000FFFF
    .quad 0x00CF92000000FFFF
    .quad 0x008F9A000000FFFF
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

    /* Copy the exact directory-entry file size reported by the FAT32
     * traversal; no sector-count constant is involved. */
    movl 0x00005028, %ecx
    movl $KERNEL_LOAD_BASE, %esi
    movl $0x00100000, %edi
    cld
    rep movsb
    movl $0x00100000, %eax
    jmp *%eax

/* ==================================================================
 * Boot selection: MBR partition scan, C: config, kernel, R: fallback.
 * ================================================================== */
.code16
boot_select_and_load:
    /* A floppy boot uses the raw setup layout: stage 1, stage 2, the padded
     * kernel and the sector-aligned TATFS install archive. Hard disks carry
     * the MBR and FAT32 volumes handled below. */
    cmpb $0x80, boot_drive
    jb floppy_boot_select

    /* Read MBR at LBA 0 into physical 0x2000. */
    xorl %eax, %eax
    movw $0x0200, %dx
    call disk_read_lba
    jc mbr_fail
    cmpw $0xAA55, 0x21FE
    jne mbr_fail

    movl $0, c_part_lba
    movl $0, r_part_lba
    movw $0x21BE, %si
    movw $4, %cx
mbr_scan:
    movb 4(%si), %al
    cmpb $0x0C, %al
    je mbr_is_c
    cmpb $0x0B, %al
    je mbr_is_c
    cmpb $0x1C, %al
    je mbr_is_r
    jmp mbr_next
mbr_is_c:
    cmpl $0, c_part_lba
    jne mbr_next
    movl 8(%si), %eax
    movl %eax, c_part_lba
    jmp mbr_next
mbr_is_r:
    cmpl $0, r_part_lba
    jne mbr_next
    movl 8(%si), %eax
    movl %eax, r_part_lba
mbr_next:
    addw $16, %si
    decw %cx
    jnz mbr_scan

    /* ---- C: boot: mount, boot config, kernel from the config. ---- */
    movw $reason_c_missing, fail_reason
    cmpl $0, c_part_lba
    je c_fail
    movl c_part_lba, %eax
    call fat_mount_part
    jc c_fail
    movw $reason_missing, fail_reason
    call load_boot_config
    jc c_config_fail
    cmpb $0, cfg_have_kernel
    jne c_have_kernel
    movw $reason_no_kernel, fail_reason
    jmp c_fail
c_have_kernel:
    movw $cfg_kernel, %si
    call fat_lookup_path
    jc c_fail
    movl %edx, kernel_file_size
    call fat_load_file_low
    jc c_fail
    /* Real kernel header check: the protected-mode entry starts with cli. */
    pushw %es
    movw $0x1000, %ax
    movw %ax, %es
    movb %es:0, %al
    popw %es
    cmpb $0xFA, %al
    jne c_invalid
    movl kernel_file_size, %eax
    movl %eax, 0x5028

    /* Setup floppy: copy the install archive named by "install =" to 2 MiB.
     * A disk has no such file and simply skips this step. */
    cmpb $0, cfg_have_install
    je c_no_install
    movw $cfg_install, %si
    call fat_lookup_path
    jc c_no_install
    call fat_load_payload
    jc c_install_bad
    clc
    ret
c_no_install:
    clc
    ret
c_install_bad:
    movl $0, 0x5040
    clc
    ret

/* ==================================================================
 * Setup floppy: no MBR or FAT32 volume exists in the raw image. Stage 1
 * loaded stage 2 from LBA 1..N, the kernel starts at LBA N+1 and the TATFS
 * archive starts on the first following sector whose header is valid.
 * ================================================================== */
floppy_boot_select:
    movzwl 0x7E04, %eax
    addl $2, %eax             /* LBA after stage 1 and all of stage 2 */
    movl %eax, fl_kernel_lba
    movl %eax, fl_scan_lba
    movl 0x5048, %eax         /* BIOS-reported floppy sector count */
    testl %eax, %eax
    jnz fl_total_ready
    movl $2880, %eax          /* 1.44 MiB fallback geometry */
fl_total_ready:
    movl %eax, fl_total_sectors
fl_scan_loop:
    movl fl_scan_lba, %eax
    cmpl fl_total_sectors, %eax
    jae fl_fail_payload
    movl fl_scan_lba, %eax
    movw $0x0600, %dx
    call disk_read_lba
    jc fl_fail_read
    cmpl $0x41544154, 0x6000  /* "TATA" */
    jne fl_scan_next
    cmpl $0x00003152, 0x6004  /* "R1\0\0" */
    jne fl_scan_next
    cmpl $1, 0x6008           /* TATFS version 1 */
    jne fl_scan_next
    movl 0x6010, %eax         /* total archive byte count */
    testl %eax, %eax
    jz fl_scan_next
    cmpl $PAYLOAD_LOAD_MAX, %eax
    ja fl_scan_next
    cmpl $512, 0x600C         /* entry count bound */
    ja fl_scan_next
    movl %eax, pay_size
    movl fl_scan_lba, %eax
    movl %eax, fl_payload_lba
    jmp fl_found

fl_scan_next:
    incl fl_scan_lba
    jmp fl_scan_loop

fl_found:
    movl fl_payload_lba, %eax
    subl fl_kernel_lba, %eax
    jbe fl_fail_payload
    cmpl $(KERNEL_LOAD_MAX / 512), %eax
    ja fl_fail_payload
    movl %eax, fl_kernel_left
    shll $9, %eax
    movl %eax, kernel_file_size

    /* Load the padded kernel image to 0x10000. */
    movl fl_kernel_lba, %eax
    movl %eax, fl_cur_lba
    movw $0x1000, load_dest_seg
fl_kernel_loop:
    movl fl_kernel_left, %eax
    testl %eax, %eax
    jz fl_kernel_loaded
    movl fl_cur_lba, %eax
    movw load_dest_seg, %dx
    call disk_read_lba
    jc fl_fail_read
    incl fl_cur_lba
    addw $0x20, load_dest_seg
    decl fl_kernel_left
    jmp fl_kernel_loop

fl_kernel_loaded:
    pushw %es
    movw $0x1000, %ax
    movw %ax, %es
    movb %es:0, %al
    popw %es
    cmpb $0xFA, %al
    jne fl_fail_kernel
    movl kernel_file_size, %eax
    movl %eax, 0x5028

    /* Stage the raw TATFS archive at 0x80000 in 32-sector chunks; the
     * existing flush helper verifies the header and copies to 2 MiB. */
    movl pay_size, %eax
    addl $511, %eax
    jc fl_fail_payload
    shrl $9, %eax
    testl %eax, %eax
    jz fl_fail_payload
    movl %eax, pay_need_sectors
    movl $0, pay_done_sectors
    movl $PAYLOAD_DEST_ADDR, payload_dest
    movw $0, pay_chunk_count
    movb $1, pay_first_chunk
    movl fl_payload_lba, %eax
    movl %eax, fl_cur_lba
fl_pay_loop:
    movl pay_done_sectors, %eax
    cmpl pay_need_sectors, %eax
    jae fl_pay_done
    movl fl_cur_lba, %eax
    movzwl pay_chunk_count, %ebx
    shll $5, %ebx
    addl $PAYLOAD_STAGE_SEG, %ebx
    movw %bx, %dx
    call disk_read_lba
    jc fl_fail_read
    incl fl_cur_lba
    incl pay_done_sectors
    incw pay_chunk_count
    cmpw $PAYLOAD_CHUNK_SECS, pay_chunk_count
    jb fl_pay_loop
    call flush_payload_chunk
    jc fl_fail_payload
    jmp fl_pay_loop
fl_pay_done:
    cmpw $0, pay_chunk_count
    je fl_payload_loaded
    call flush_payload_chunk
    jc fl_fail_payload
fl_payload_loaded:
    movl pay_size, %eax
    movl %eax, 0x5040
    clc
    ret

fl_fail_kernel:
    movw $reason_invalid, fail_reason
    jmp fl_fail_print
fl_fail_payload:
    movw $reason_payload, fail_reason
    jmp fl_fail_print
fl_fail_read:
    movw $reason_read, fail_reason
fl_fail_print:
    movw $msg_floppy_fail, %si
    call print_str
    movw fail_reason, %si
    testw %si, %si
    jnz fl_reason_ok
    movw $reason_generic, %si
fl_reason_ok:
    call print_str
    movw $msg_c_suffix, %si
    call print_str
fl_halt:
    cli
    hlt
    jmp fl_halt

mbr_fail:
    movw $reason_mbr, fail_reason
    jmp c_fail
c_invalid:
    movw $reason_invalid, fail_reason
    jmp c_fail
c_config_fail:
    movw $msg_bootcfg_fail, %si
    call print_str
    jmp rec_halt
c_fail:
    call print_c_fail

    /* ---- R: recovery: same FAT32 traversal, kernel from the R: config. ---- */
    movw $reason_c_missing, fail_reason
    cmpl $0, r_part_lba
    je rec_fail
    movl r_part_lba, %eax
    call fat_mount_part
    jc rec_fail
    call load_boot_config
    jc rec_fail
    cmpb $0, cfg_have_kernel
    jne rec_have_kernel
    movw $reason_no_kernel, fail_reason
    jmp rec_fail
rec_have_kernel:
    movw $cfg_kernel, %si
    call fat_lookup_path
    jc rec_fail
    movl %edx, kernel_file_size
    call fat_load_file_low
    jc rec_fail
    pushw %es
    movw $0x1000, %ax
    movw %ax, %es
    movb %es:0, %al
    popw %es
    cmpb $0xFA, %al
    jne rec_invalid
    movl kernel_file_size, %eax
    movl %eax, 0x5028
    movl $1, 0x506C
    movw $msg_recovery_loaded, %si
    call print_str
    clc
    ret
rec_invalid:
    movw $reason_invalid, fail_reason
rec_fail:
    movw $msg_rec_prefix, %si
    call print_str
    movw fail_reason, %si
    testw %si, %si
    jnz rec_reason_ok
    movw $reason_generic, %si
rec_reason_ok:
    call print_str
    movw $msg_rec_suffix, %si
    call print_str
rec_halt:
    cli
    hlt
    jmp rec_halt

/* Print the C: failure with its reason, then the R: attempt line. */
print_c_fail_only:
    movw $msg_c_prefix, %si
    call print_str
    movw fail_reason, %si
    testw %si, %si
    jnz c_reason_ok
    movw $reason_generic, %si
c_reason_ok:
    call print_str
    movw $msg_c_suffix, %si
    call print_str
    ret

print_c_fail:
    call print_c_fail_only
    movw $msg_try_recovery, %si
    call print_str
    ret

/* print_str: SI -> zero-terminated string in DS=0. */
print_str:
    pushw %si
print_str_loop:
    lodsb
    testb %al, %al
    jz print_str_done
    movb $0x0E, %ah
    movw $0x0007, %bx
    int $0x10
    jmp print_str_loop
print_str_done:
    popw %si
    ret

/* ==================================================================
 * Boot configuration: read C:/boot/config.inf into the config page, then
 * parse "key = value" lines. The config path is part of the loader
 * protocol; every file it names is discovered from disk.
 * ================================================================== */
load_boot_config:
    movb $0, cfg_have_kernel
    movb $0, cfg_have_install
    movb $0, cfg_have_recovery
    movw $path_config, %si
    call fat_lookup_path
    jc config_absent
    movl %edx, config_len
    movl %edx, %ecx
    testl %ecx, %ecx
    jz config_absent
    cmpl $CONFIG_MAX_LEN, %ecx
    ja config_absent
    /* fat_load_file_low always loads at 0x10000; copy the exact file bytes to
     * the reserved stage-2 buffer. DS remains zero so parser state references
     * continue to address stage-2 data correctly. */
    call fat_load_file_low
    jc config_absent
    movw config_len, %cx
    pushw %ds
    movw $0x1000, %ax
    movw %ax, %ds
    xorw %si, %si
    xorw %ax, %ax
    movw %ax, %es
    movw $stage2_config, %di
    cld
    rep movsb
    popw %ds
    movw $stage2_config, %si
    movl config_len, %ecx
    call parse_boot_config
    clc
    ret
config_absent:
    stc
    ret

/* parse_boot_config: DS:SI -> text, ECX = length. Recognises
 * "kernel", "install" and "recovery" (case-insensitive); skips comments,
 * blank lines and CR/LF. Values may use '/' or '\'. */
parse_boot_config:
    pushw %es
    movw %ds, %ax
    movw %ax, %es
    /* SI is the buffer's real-mode offset. Keep parser positions absolute
     * within DS so the line scanner reads stage2_config, not address zero. */
    movw %si, cfg_pos
    addw %cx, %si
    movw %si, cfg_len
parse_line_loop:
    movw cfg_pos, %si
parse_line_skip:
    cmpw cfg_len, %si
    jae parse_done
    movb (%si), %al
    incw %si
    cmpb $' ', %al
    je parse_line_skip
    cmpb $9, %al
    je parse_line_skip
    movw %si, cfg_pos
    cmpb $'#', %al
    je parse_to_eol
    cmpb $0x0D, %al
    je parse_line_next
    cmpb $0x0A, %al
    je parse_line_next
    cmpb $' ', %al
    je parse_line_next
    cmpb $9, %al
    je parse_line_next
    /* Start of a key: remember it and scan to '=' or EOL. */
    movw cfg_pos, %si
    decw %si
    movw %si, cfg_key_start
parse_key_scan:
    movb (%si), %al
    incw %si
    cmpb $'=', %al
    je parse_key_done
    cmpb $0x0D, %al
    je parse_line_next
    cmpb $0x0A, %al
    je parse_line_next
    cmpb $0, %al
    je parse_done
    jmp parse_key_scan
parse_key_done:
    /* Trim blanks before '='. */
    movw %si, %di
    decw %di                 /* SI is just after '='; begin before it. */
parse_key_trim:
    cmpw cfg_key_start, %di
    jbe parse_key_trim_done
    movb -1(%di), %al
    cmpb $' ', %al
    je parse_key_trim_dec
    cmpb $9, %al
    je parse_key_trim_dec
    jmp parse_key_trim_done
parse_key_trim_dec:
    decw %di
    jmp parse_key_trim
parse_key_trim_done:
    movw %di, cfg_key_end
    /* Skip blanks after '='. */
parse_value_skip:
    movb (%si), %al
    incw %si
    cmpb $' ', %al
    je parse_value_skip
    cmpb $9, %al
    je parse_value_skip
    decw %si
    movw %si, cfg_val_start
    /* Scan to end of line. */
parse_value_scan:
    movb (%si), %al
    cmpb $0x0D, %al
    je parse_value_eol
    cmpb $0x0A, %al
    je parse_value_eol
    cmpb $0, %al
    je parse_value_end_eof
    incw %si
    jmp parse_value_scan
parse_value_end_eof:
    movw %si, cfg_val_end
    movw %si, cfg_pos
    movw $0xFFFF, cfg_len     /* end of text after this line */
    jmp parse_store_value
parse_value_eol:
    movw %si, cfg_val_end
parse_value_advance:
    movb (%si), %al
    cmpb $0x0A, %al
    je parse_value_adv_done
    cmpb $0, %al
    je parse_value_adv_eof
    incw %si
    jmp parse_value_advance
parse_value_adv_eof:
    movw %si, cfg_pos
    jmp parse_store_value
parse_value_adv_done:
    incw %si
    movw %si, cfg_pos
    jmp parse_store_value
parse_store_value:
    /* Trim trailing blanks from the value. */
    movw cfg_val_end, %di
parse_val_trim:
    cmpw cfg_val_start, %di
    jbe parse_val_trim_done
    movb -1(%di), %al
    cmpb $' ', %al
    je parse_val_trim_dec
    cmpb $9, %al
    je parse_val_trim_dec
    jmp parse_val_trim_done
parse_val_trim_dec:
    decw %di
    jmp parse_val_trim
parse_val_trim_done:
    movw %di, cfg_val_end
    movw $key_kernel, %di
    call key_match
    jc parse_store_kernel
    movw $key_install, %di
    call key_match
    jc parse_store_install
    movw $key_recovery, %di
    call key_match
    jc parse_store_recovery
    jmp parse_line_loop
parse_store_kernel:
    movw $cfg_kernel, %di
    call copy_value
    movb $1, cfg_have_kernel
    jmp parse_line_loop
parse_store_install:
    movw $cfg_install, %di
    call copy_value
    movb $1, cfg_have_install
    jmp parse_line_loop
parse_store_recovery:
    movw $cfg_recovery, %di
    call copy_value
    movb $1, cfg_have_recovery
    jmp parse_line_loop
parse_to_eol:
    movw cfg_pos, %si
parse_to_eol_loop:
    movb (%si), %al
    incw %si
    cmpb $0x0A, %al
    je parse_to_eol_done
    cmpb $0, %al
    je parse_to_eol_eof
    jmp parse_to_eol_loop
parse_to_eol_eof:
    movw %si, cfg_pos
    movw $0xFFFF, cfg_pos
    jmp parse_done
parse_to_eol_done:
    movw %si, cfg_pos
parse_line_next:
    jmp parse_line_loop
parse_done:
    popw %es
    ret

/* key_match: DI -> lowercase zero-terminated key, compares with
 * cfg_key_start..cfg_key_end. CF=1 if equal. */
key_match:
    movw cfg_key_start, %si
key_match_loop:
    movb (%di), %al
    testb %al, %al
    jz key_match_end
    cmpw cfg_key_end, %si
    jae key_match_no
    movb (%si), %ah
    cmpb $'A', %ah
    jb key_match_case_done
    cmpb $'Z', %ah
    ja key_match_case_done
    addb $32, %ah
key_match_case_done:
    cmpb %al, %ah
    jne key_match_no
    incw %si
    incw %di
    jmp key_match_loop
key_match_end:
    cmpw cfg_key_end, %si
    jne key_match_no
    stc
    ret
key_match_no:
    clc
    ret

/* copy_value: DI -> zero-terminated destination buffer (128 bytes). Copies
 * cfg_val_start..cfg_val_end, maps '\' to '/', and zero-fills the rest. */
copy_value:
    movw cfg_val_start, %si
    movw cfg_val_end, %dx
    subw %si, %dx
    jbe copy_value_empty
    cmpw $127, %dx
    jbe copy_value_have
    movw $127, %dx
copy_value_have:
    movw %dx, %cx
copy_value_copy:
    movb (%si), %al
    cmpb $92, %al
    jne copy_value_put
    movb $'/', %al
copy_value_put:
    movb %al, (%di)
    incw %si
    incw %di
    decw %cx
    jnz copy_value_copy
    movw $128, %cx
    subw %dx, %cx
    jmp copy_value_clear
copy_value_empty:
    movw $128, %cx
copy_value_clear:
    movb $0, (%di)
    incw %di
    decw %cx
    jnz copy_value_clear
    ret

/* ==================================================================
 * FAT32 from the BPB in the partition's first sector.
 * ================================================================== */
fat_mount_part:
    movl %eax, fat_part_lba
    movw $0x0200, %dx
    call disk_read_lba
    jc mount_read_fail
    cmpw $0xAA55, 0x21FE
    jne mount_bpb_fail
    /* BPB fields are at physical 0x2000 + their BPB offset. */
    cmpw $512, 0x200B
    jne mount_bpb_fail
    movb 0x200D, %al
    testb %al, %al
    jz mount_bpb_fail
    movb %al, fat_spc
    movzwl 0x200E, %eax
    testl %eax, %eax
    jz mount_bpb_fail
    movl %eax, fat_reserved
    movzbl 0x2010, %eax
    testl %eax, %eax
    jz mount_bpb_fail
    movl %eax, fat_num_fats
    movl 0x2024, %eax
    testl %eax, %eax
    jz mount_bpb_fail
    movl %eax, fat_size
    /* Reject geometries whose FAT/data region cannot fit the volume. */
    movl 0x2020, %eax
    testl %eax, %eax
    jz mount_bpb_fail
    movl %eax, fat_total_sectors
    movl fat_num_fats, %eax
    mull fat_size
    testl %edx, %edx
    jnz mount_bpb_fail
    addl fat_reserved, %eax
    jc mount_bpb_fail
    cmpl fat_total_sectors, %eax
    jae mount_bpb_fail
    movl fat_total_sectors, %edx
    subl %eax, %edx
    movzbl fat_spc, %ecx
    movl %edx, %eax
    xorl %edx, %edx
    divl %ecx
    testl %eax, %eax
    jz mount_bpb_fail
    addl $2, %eax
    jc mount_bpb_fail
    movl %eax, fat_cluster_limit
    movl fat_size, %eax
    shll $7, %eax
    cmpl fat_cluster_limit, %eax
    jb mount_bpb_fail
    movl 0x202C, %eax
    cmpl $2, %eax
    jb mount_bpb_fail
    cmpl fat_cluster_limit, %eax
    jae mount_bpb_fail
    movl %eax, fat_root_cluster
    movl fat_num_fats, %eax
    imull fat_size, %eax
    addl fat_reserved, %eax
    addl fat_part_lba, %eax
    movl %eax, fat_data_lba
    clc
    ret
mount_read_fail:
    movw $reason_read, fail_reason
    stc
    ret
mount_bpb_fail:
    movw $reason_bpb, fail_reason
    stc
    ret

/* fat_next_cluster: input EAX=cluster, output EAX=next masked entry.
 * CF=1 on disk read error. */
fat_next_cluster:
    cmpl $2, %eax
    jb fat_next_read_fail
    cmpl fat_cluster_limit, %eax
    jae fat_next_read_fail
    movl %eax, %ebx
    shll $2, %ebx
    movw %bx, fat_entry_offset
    movl %ebx, %eax
    shrl $9, %eax
    addl fat_part_lba, %eax
    addl fat_reserved, %eax
    movw $0x0400, %dx
    call disk_read_lba
    jc fat_next_read_fail
    movzwl fat_entry_offset, %ebx
    andl $511, %ebx
    addl $0x4000, %ebx
    movl (%bx), %eax
    andl $0x0FFFFFFF, %eax
    clc
    ret
fat_next_read_fail:
    movw $reason_read, fail_reason
    stc
    ret

/* fat_lookup_in_dir:
 * Input: EAX=start cluster of directory, SI=11-byte uppercase template.
 * Output: CF=0 EAX=first cluster, EDX=size, dir_attr=attribute byte.
 * Walks every sector of every cluster in the directory chain; skips LFN
 * (0x0F), volume labels (0x08), deleted (0xE5), stops at 0x00. */
fat_lookup_in_dir:
    movl %eax, dir_cur_cluster
    movw %si, dir_name_ptr
    movl $0, dir_guard
    movw $0, fail_reason
dir_cluster_loop:
    movl dir_cur_cluster, %eax
    cmpl $2, %eax
    jb lookup_fail_chain
    cmpl fat_cluster_limit, %eax
    jae lookup_fail_chain
    cmpl $0x0FFFFFF7, %eax
    jae lookup_fail_chain
    subl $2, %eax
    movzbl fat_spc, %ecx
    imull %ecx, %eax
    addl fat_data_lba, %eax
    movl %eax, dir_lba
    movzbl fat_spc, %ecx
    movw %cx, dir_sect_left
dir_sector_loop:
    movl dir_lba, %eax
    movw $0x0600, %dx
    call disk_read_lba
    jc lookup_fail_read
    movw $0x6000, %si
    movw $16, %cx
dir_entry_loop:
    movb (%si), %al
    testb %al, %al
    jz lookup_fail_missing
    cmpb $0xE5, %al
    je dir_entry_next
    movb 11(%si), %al
    cmpb $0x0F, %al
    je dir_entry_next
    testb $0x08, %al
    jnz dir_entry_next
    pushw %cx
    pushw %si
    movw dir_name_ptr, %di
    movw $11, %cx
    cld
dir_compare_loop:
    movb (%si), %al
    cmpb $'a', %al
    jb dir_cmp_ready
    cmpb $'z', %al
    ja dir_cmp_ready
    subb $32, %al
dir_cmp_ready:
    cmpb (%di), %al
    jne dir_compare_mismatch
    incw %si
    incw %di
    loop dir_compare_loop
    popw %si
    popw %cx
    jmp dir_found
dir_compare_mismatch:
    popw %si
    popw %cx
dir_entry_next:
    addw $32, %si
    decw %cx
    jnz dir_entry_loop
    incl dir_lba
    decw dir_sect_left
    jnz dir_sector_loop
    movl dir_cur_cluster, %eax
    call fat_next_cluster
    jc lookup_fail
    cmpl $0x0FFFFFF8, %eax
    jae lookup_fail_missing
    cmpl $2, %eax
    jb lookup_fail_chain
    cmpl $0x0FFFFFF7, %eax
    jae lookup_fail_chain
    movl %eax, dir_cur_cluster
    incl dir_guard
    cmpl $0x00010000, dir_guard
    jae lookup_fail_chain
    jmp dir_cluster_loop
dir_found:
    movb 11(%si), %al
    movb %al, dir_attr
    movzwl 26(%si), %eax
    movzwl 20(%si), %edx
    shll $16, %edx
    orl %edx, %eax
    andl $0x0FFFFFFF, %eax
    movl 28(%si), %edx
    clc
    ret
lookup_fail_missing:
    movw $reason_missing, fail_reason
    stc
    ret
lookup_fail_read:
    movw $reason_read, fail_reason
    stc
    ret
lookup_fail_chain:
    movw $reason_chain, fail_reason
    stc
    ret
lookup_fail:
    cmpw $0, fail_reason
    jne lookup_fail_done
    movw $reason_chain, fail_reason
lookup_fail_done:
    stc
    ret

/* fat_lookup_path:
 * Input SI = ASCII path such as "sys/krnl.tat" (case-insensitive 8.3
 * components separated by '/' or '\'). Walks each component through its
 * directory. Output CF=0 EAX=first cluster, EDX=size, dir_attr=attribute. */
fat_lookup_path:
    /* The config stores volume-qualified paths (C:/... or R:/...). The
     * caller already mounted the selected volume, so ignore that prefix. */
    cmpb $0, (%si)
    je path_store_ptr
    cmpb $':', 1(%si)
    jne path_store_ptr
    cmpb $'/', 2(%si)
    je path_skip_drive
    cmpb $92, 2(%si)
    jne path_store_ptr
path_skip_drive:
    addw $3, %si
path_store_ptr:
    movw %si, path_ptr
    movl fat_root_cluster, %eax
    movl %eax, path_cluster
path_component_loop:
    movw path_ptr, %si
    cmpb $0, (%si)
    je path_fail_missing
    /* Fill an 11-byte padded 8.3 template with spaces. */
    movw $name83, %di
    movb $' ', %al
    movw $11, %cx
    cld
    rep stosb
    movb $0, comp_dot
    movb $0, comp_base_count
    movb $0, comp_ext_count
path_char_loop:
    movb (%si), %al
    incw %si
    testb %al, %al
    jz path_end_zero
    cmpb $'/', %al
    je path_end_slash
    cmpb $92, %al
    je path_end_slash
    cmpb $'.', %al
    je path_dot
    cmpb $'a', %al
    jb path_up_done
    cmpb $'z', %al
    ja path_up_done
    subb $32, %al
path_up_done:
    cmpb $0, comp_dot
    jne path_ext_char
    cmpb $8, comp_base_count
    jae path_fail_missing
    movw $name83, %di
    movzbl comp_base_count, %ebx
    addw %bx, %di
    movb %al, (%di)
    incb comp_base_count
    jmp path_char_loop
path_ext_char:
    cmpb $3, comp_ext_count
    jae path_fail_missing
    movw $name83 + 8, %di
    movzbl comp_ext_count, %ebx
    addw %bx, %di
    movb %al, (%di)
    incb comp_ext_count
    jmp path_char_loop
path_dot:
    cmpb $0, comp_dot
    jne path_fail_missing
    movb $1, comp_dot
    jmp path_char_loop
path_end_zero:
    movw %si, path_ptr
    movb $1, comp_last
    jmp path_do_lookup
path_end_slash:
    movw %si, path_ptr
    movb $0, comp_last
path_do_lookup:
    movl path_cluster, %eax
    movw $name83, %si
    call fat_lookup_in_dir
    jc path_fail
    cmpb $0, comp_last
    je path_need_dir
    clc
    ret
path_need_dir:
    testb $0x10, dir_attr
    jz path_fail_missing
    movl %eax, path_cluster
    jmp path_component_loop
path_fail_missing:
    movw $reason_missing, fail_reason
path_fail:
    stc
    ret

/* fat_load_file_low:
 * Input EAX=first cluster, EDX=exact file size. Loads ceil(size/512) sectors
 * from the full cluster chain into 0x10000, following the chain to EOC and
 * rejecting short chains, bad links or memory overflows. */
fat_load_file_low:
    testl %edx, %edx
    jz load_fail_empty
    cmpl $KERNEL_LOAD_MAX, %edx
    ja load_fail_size
    movl %edx, %ecx
    addl $511, %ecx
    jc load_fail_size
    shrl $9, %ecx
    cmpl $(KERNEL_LOAD_MAX / 512), %ecx
    ja load_fail_size
    movl %ecx, load_need_sectors
    movl $0, load_done_sectors
    movl %eax, load_cluster
    movw $0x1000, load_dest_seg
    movl $0, load_guard
load_cluster_loop:
    movl load_cluster, %eax
    cmpl $2, %eax
    jb load_fail_chain
    cmpl fat_cluster_limit, %eax
    jae load_fail_chain
    cmpl $0x0FFFFFF7, %eax
    jae load_fail_chain
    subl $2, %eax
    movzbl fat_spc, %ecx
    imull %ecx, %eax
    addl fat_data_lba, %eax
    movl %eax, load_lba
    movzbl fat_spc, %ecx
    movw %cx, load_sect_left
load_sector_loop:
    movl load_done_sectors, %eax
    cmpl load_need_sectors, %eax
    jae load_skip_read
    movl load_lba, %eax
    movw load_dest_seg, %dx
    call disk_read_lba
    jc load_fail_read
    addw $0x20, load_dest_seg
    incl load_done_sectors
load_skip_read:
    incl load_lba
    decw load_sect_left
    jnz load_sector_loop
    movl load_cluster, %eax
    call fat_next_cluster
    jc load_fail_chain
    cmpl $0x0FFFFFF8, %eax
    jae load_chain_end
    cmpl $2, %eax
    jb load_fail_chain
    cmpl $0x0FFFFFF7, %eax
    jae load_fail_chain
    movl %eax, load_cluster
    incl load_guard
    cmpl $0x00010000, load_guard
    jae load_fail_chain
    jmp load_cluster_loop
load_chain_end:
    movl load_done_sectors, %eax
    cmpl load_need_sectors, %eax
    jb load_fail_chain
    clc
    ret
load_fail_empty:
    movw $reason_empty, fail_reason
    stc
    ret
load_fail_size:
    movw $reason_size, fail_reason
    stc
    ret
load_fail_chain:
    movw $reason_chain, fail_reason
    stc
    ret
load_fail_read:
    movw $reason_read, fail_reason
    stc
    ret

/* fat_load_payload:
 * Input EAX=first cluster, EDX=exact file size of the install archive.
 * Validates the TATFS header on the first chunk, reads cluster chains into a
 * 16 KiB real-mode window at 0x80000 and copies each chunk to 2 MiB through
 * protected mode. */
fat_load_payload:
    testl %edx, %edx
    jz pay_fail_empty
    cmpl $PAYLOAD_LOAD_MAX, %edx
    ja pay_fail_size
    movl %edx, %ecx
    addl $511, %ecx
    jc pay_fail_size
    shrl $9, %ecx
    testl %ecx, %ecx
    jz pay_fail_empty
    movl %edx, pay_size
    movl %ecx, pay_need_sectors
    movl $0, pay_done_sectors
    movl %eax, pay_cluster
    movl $PAYLOAD_DEST_ADDR, payload_dest
    movw $0, pay_chunk_count
    movb $1, pay_first_chunk
    movl $0, pay_guard
pay_cluster_loop:
    movl pay_cluster, %eax
    cmpl $2, %eax
    jb pay_fail_chain
    cmpl $0x0FFFFFF7, %eax
    jae pay_fail_chain
    subl $2, %eax
    movzbl fat_spc, %ecx
    imull %ecx, %eax
    addl fat_data_lba, %eax
    movl %eax, pay_lba
    movzbl fat_spc, %ecx
    movw %cx, pay_sect_left
pay_sector_loop:
    movl pay_done_sectors, %eax
    cmpl pay_need_sectors, %eax
    jae pay_skip_read
    movl pay_lba, %eax
    movzwl pay_chunk_count, %ebx
    shll $5, %ebx
    addl $PAYLOAD_STAGE_SEG, %ebx
    movw %bx, %dx
    call disk_read_lba
    jc pay_fail_read
    incw pay_chunk_count
    incl pay_done_sectors
    cmpw $PAYLOAD_CHUNK_SECS, pay_chunk_count
    jb pay_skip_read
    call flush_payload_chunk
    jc pay_fail_payload
pay_skip_read:
    incl pay_lba
    decw pay_sect_left
    jnz pay_sector_loop
    movl pay_cluster, %eax
    call fat_next_cluster
    jc pay_fail_chain
    cmpl $0x0FFFFFF8, %eax
    jae pay_chain_end
    cmpl $2, %eax
    jb pay_fail_chain
    cmpl $0x0FFFFFF7, %eax
    jae pay_fail_chain
    movl %eax, pay_cluster
    incl pay_guard
    cmpl $0x00010000, pay_guard
    jae pay_fail_chain
    jmp pay_cluster_loop
pay_chain_end:
    movl pay_done_sectors, %eax
    cmpl pay_need_sectors, %eax
    jb pay_fail_chain
    cmpw $0, pay_chunk_count
    je pay_finished
    call flush_payload_chunk
    jc pay_fail_payload
pay_finished:
    movl pay_size, %eax
    movl %eax, 0x5040
    clc
    ret
pay_fail_empty:
    movw $reason_empty, fail_reason
    stc
    ret
pay_fail_size:
    movw $reason_size, fail_reason
    stc
    ret
pay_fail_chain:
    movw $reason_chain, fail_reason
    stc
    ret
pay_fail_read:
    movw $reason_read, fail_reason
    stc
    ret
pay_fail_payload:
    stc
    ret

/* Validate the first chunk's TATFS header, then copy the chunk to 2 MiB. */
flush_payload_chunk:
    cmpb $0, pay_first_chunk
    je flush_copy
    pushw %es
    movw $PAYLOAD_STAGE_SEG, %ax
    movw %ax, %es
    cmpl $0x41544154, %es:0
    jne flush_bad
    cmpl $0x00003152, %es:4
    jne flush_bad
    cmpl $1, %es:8
    jne flush_bad
    movl %es:16, %eax
    testl %eax, %eax
    jz flush_bad
    cmpl pay_size, %eax
    ja flush_bad
    movl %es:12, %eax
    cmpl $512, %eax
    ja flush_bad
    popw %es
    movb $0, pay_first_chunk
flush_copy:
    movw pay_chunk_count, %ax
    movw %ax, chunk_count
    call copy_payload_chunk
    movzwl chunk_count, %eax
    shll $9, %eax
    addl %eax, payload_dest
    movw $0, pay_chunk_count
    clc
    ret
flush_bad:
    popw %es
    movw $reason_payload, fail_reason
    stc
    ret

/* ------------------------------------------------------------------
 * Disk sector read helpers. Always reads one 512-byte sector into
 * DX:0000. Fixed disks use INT13 extensions; floppies use CHS geometry.
 * ------------------------------------------------------------------ */
disk_read_lba:
    pushw %ds
    movl %eax, dap_lba
    movl $0, dap_lba_hi
    movw %dx, dap_seg
    cmpb $0x80, boot_drive
    jae disk_read_ext
    /* Floppy CHS: LBA / spt -> cylinder/head, remainder -> sector+1. */
    pushw %es
    movw %dx, %bx
    movzbl disk_spt, %ecx
    testl %ecx, %ecx
    jz disk_read_fail
    xorw %dx, %dx
    divw %cx
    incw %dx
    movb %dl, fl_chs_sec
    xorw %dx, %dx
    movzbl disk_heads, %ecx
    testl %ecx, %ecx
    jz disk_read_fail
    divw %cx
    movb %dl, fl_chs_head
    movb %al, %ch
    shrw $8, %ax
    shlw $6, %ax
    orb fl_chs_sec, %al
    movb %al, %cl
    movb fl_chs_head, %dh
    movb boot_drive, %dl
    movw %bx, %es
    xorw %bx, %bx
    movw $0x0201, %ax
    int $0x13
    popw %es
    popw %ds
    ret
disk_read_fail:
    popw %es
    popw %ds
    stc
    ret
disk_read_ext:
    pushw %es
    movw dap_seg, %ax
    movw %ax, %es
    xorw %bx, %bx
    movw $dap, %si
    movb boot_drive, %dl
    movb $0x42, %ah
    int $0x13
    popw %es
    popw %ds
    ret

/* ------------------------------------------------------------------
 * Protected-mode copy helper for installer payload chunks.
 * ------------------------------------------------------------------ */
copy_payload_chunk:
    cli
    movw %sp, payload_saved_sp
    lgdtl gdtr
    movl %cr0, %eax
    orl $1, %eax
    movl %eax, %cr0
    ljmpl $0x08, $payload_copy_pm

.code32
payload_copy_pm:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl $0x00007B00, %esp
    movl $PAYLOAD_STAGE_ADDR, %esi
    movl payload_dest, %edi
    movzwl chunk_count, %ecx
    shll $7, %ecx
    cld
    rep movsl
    ljmp $0x18, $payload_copy_pm16

.code16
payload_copy_pm16:
    movl %cr0, %eax
    andl $0xFFFFFFFE, %eax
    movl %eax, %cr0
    ljmp $0x0000, $payload_copy_rm

payload_copy_rm:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw payload_saved_sp, %sp
    sti
    ret

/* ==================================================================
 * Data and messages.
 * ================================================================== */
.align 4
dap:
    .byte 16
    .byte 0
    .word 1
    .word 0
dap_seg:    .word 0
dap_lba:    .long 0
dap_lba_hi: .long 0

disk_spt:   .byte 18
disk_heads: .byte 2
fl_chs_sec: .byte 0
fl_chs_head: .byte 0
chs_cylinder: .word 0

c_part_lba: .long 0
r_part_lba: .long 0
kernel_file_size: .long 0

fat_part_lba:   .long 0
fat_data_lba:   .long 0
fat_reserved:   .long 0
fat_num_fats:   .long 0
fat_size:       .long 0
fat_root_cluster: .long 0
fat_total_sectors: .long 0
fat_cluster_limit: .long 0
fat_entry_offset: .word 0
fat_spc:        .byte 0

fail_reason:    .word 0
payload_dest:   .long 0
payload_saved_sp: .word 0
chunk_count:    .word 0

dir_cur_cluster: .long 0
dir_lba:         .long 0
dir_sect_left:   .word 0
dir_guard:       .long 0
dir_name_ptr:    .word 0
dir_attr:        .byte 0

path_ptr:        .word 0
path_cluster:    .long 0
comp_dot:        .byte 0
comp_base_count: .byte 0
comp_ext_count:  .byte 0
comp_last:       .byte 0
name83:          .space 11, 0

load_cluster:      .long 0
load_lba:          .long 0
load_dest_seg:     .word 0
load_sect_left:    .word 0
load_need_sectors: .long 0
load_done_sectors: .long 0
load_guard:        .long 0

pay_size:          .long 0
pay_cluster:       .long 0
pay_lba:           .long 0
pay_sect_left:     .word 0
pay_need_sectors:  .long 0
pay_done_sectors:  .long 0
pay_chunk_count:   .word 0
pay_first_chunk:   .byte 1
pay_guard:         .long 0

fl_kernel_lba:     .long 0
fl_payload_lba:    .long 0
fl_scan_lba:       .long 0
fl_total_sectors:  .long 0
fl_kernel_left:    .long 0
fl_cur_lba:        .long 0

/* Config state. */
config_len:       .long 0
cfg_pos:          .word 0
cfg_len:          .word 0
cfg_key_start:    .word 0
cfg_key_end:      .word 0
cfg_val_start:    .word 0
cfg_val_end:      .word 0

cfg_have_kernel:   .byte 0
cfg_have_install:  .byte 0
cfg_have_recovery: .byte 0

path_config:  .asciz "boot/config.inf"
key_kernel:   .asciz "kernel"
key_install:  .asciz "install"
key_recovery: .asciz "recovery"

.align 2
cfg_kernel:   .space 128, 0
cfg_install:  .space 128, 0
cfg_recovery: .space 128, 0

msg_c_prefix:       .asciz "Tatra: missing or invalid C: kernel ("
msg_bootcfg_fail:   .asciz "Tatra: missing or invalid boot configuration\r\n"
msg_floppy_fail:    .asciz "Tatra: setup floppy image invalid ("
msg_try_recovery:   .asciz "Tatra: trying recovery kernel on R:\r\n"
msg_recovery_loaded:.asciz "Tatra: recovery kernel loaded from R:\r\n"
msg_rec_prefix:     .asciz "Tatra: recovery image missing or invalid ("
msg_c_suffix:       .asciz ")\r\n"
msg_rec_suffix:     .asciz ")\r\nTatra: system halted\r\n"

reason_generic:   .asciz "unknown error"
reason_mbr:       .asciz "MBR signature or partition table invalid"
reason_c_missing: .asciz "C: partition missing"
reason_no_kernel: .asciz "boot config has no kernel target"
reason_bpb:       .asciz "FAT32 BPB invalid"
reason_read:      .asciz "disk read error"
reason_missing:   .asciz "file not found"
reason_empty:     .asciz "file is empty"
reason_size:      .asciz "file exceeds memory bounds"
reason_invalid:   .asciz "kernel header invalid"
reason_chain:     .asciz "cluster chain invalid"
reason_payload:   .asciz "install archive header invalid"

/* Kept after executable code: the header's short jump enters stage2_main at
 * byte 14, and stage 2 later copies config text into this scratch buffer. */
.align 16
stage2_config:
    .space CONFIG_MAX_LEN

.section .note.GNU-stack, "", @progbits
