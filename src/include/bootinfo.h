/*
 * bootinfo.h - Boot contract shared by the stage-2 loader and the kernel.
 *
 * The loader owns the low-memory layout: it fills this structure at 0x5000,
 * drops the E820 table at 0x6000 and the active VBE mode entry at 0x6800.
 * Keeping the struct packed and fixed matters because 16-bit assembly writes
 * it field by field and the kernel reads it before any C runtime exists.
 *
 * Author: PomWindowser, 2026
 */

#ifndef TATRA_BOOTINFO_H
#define TATRA_BOOTINFO_H

#define BOOT_INFO_MAGIC    0x52544154u  /* "TATR" in little-endian bytes */
#define BOOT_INFO_VERSION  1u
#define BOOT_INFO_ADDR     0x00005000u
#define BOOT_MMAP_ADDR     0x00006000u
#define BOOT_MMAP_MAX      32u
#define BOOT_MODE_TABLE    0x00006800u
#define BOOT_MODE_MAX      8u
#define BOOT_MODE_ENTRY    24u
#define BOOT_KERNEL_ADDR   0x00100000u
#define BOOT_ARCHIVE_ADDR  0x00200000u
/* Stage 2 accepts an install archive up to this size; it is a memory bound,
 * not a build-time file size. */
#define BOOT_ARCHIVE_MAX   0x00200000u

/* AP trampoline: the kernel copies its runtime stub into this page because an
 * INIT-SIPI-SIPI starts the secondary core in real mode at a 4 KiB boundary
 * below 1 MiB. */
#define BOOT_AP_TRAMPOLINE 0x00007000u

struct boot_mmap_entry {
    unsigned long long base;
    unsigned long long length;
    unsigned int type;
    unsigned int acpi;
} __attribute__((packed));

struct boot_mode_entry {
    unsigned short mode;
    unsigned short bpp;
    unsigned int width;
    unsigned int height;
    unsigned int pitch;
    unsigned int framebuffer;
    unsigned int reserved;
} __attribute__((packed));

struct boot_info {
    unsigned int magic;         /* 0x00 */
    unsigned int version;       /* 0x04 */
    unsigned int framebuffer;   /* 0x08 */
    unsigned int pitch;         /* 0x0C */
    unsigned int width;         /* 0x10 */
    unsigned int height;        /* 0x14 */
    unsigned int bpp;           /* 0x18 */
    unsigned int mmap_addr;     /* 0x1C */
    unsigned int mmap_count;    /* 0x20 */
    unsigned int kernel_addr;   /* 0x24 */
    unsigned int kernel_size;   /* 0x28, kernel file size from its FAT entry */
    unsigned int boot_drive;    /* 0x2C */
    unsigned int mode_count;    /* 0x30 */
    unsigned int mode_table;    /* 0x34 */
    unsigned int active_mode;   /* 0x38 */
    unsigned int boot_size;     /* 0x3C, stage-2 bytes resident at 0x7C00 */
    unsigned int archive_size;  /* 0x40, exact install.tat size, 0 when absent */
    unsigned int floppy_count;  /* 0x44, BIOS equipment-list floppy count */
    unsigned int floppy_sectors; /* 0x48, BIOS-reported floppy geometry */
    unsigned int vol_lba[4];     /* 0x4C, installer volume addresses */
    unsigned int vol_sec[4];     /* 0x5C, installer volume sizes */
    unsigned int recovery_boot;  /* 0x6C, set when R: recovery kernel booted */
} __attribute__((packed));

#endif
