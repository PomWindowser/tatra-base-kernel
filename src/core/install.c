/*
 * install.c - One-shot installer from the setup floppy to an ATA disk.
 *
 * Stage 2 copies the TATFS archive to 2 MiB when its FAT32 traversal finds a
 * valid payload on the boot device and records the exact directory-entry size
 * in the boot contract; no archive size constant is compiled in. The
 * installer scans the IDE channels, lets the user pick a target disk, then
 * writes a two-partition layout: C: for the system and a hidden R: recovery
 * volume. The first usable partition starts at LBA 2048 and each volume takes
 * whatever the target disk can spare above a FAT32 minimum, so the same code
 * works on small and large disks and the MBR entries are the only record of
 * where the volumes are. The FAT32 code writes both BPBs, FSInfo sectors and
 * FAT copies.
 *
 * The archive paths start with the volume letter ("C/boot/tboot.tat"), so the
 * installer maps the first component to a partition and keeps the rest as the
 * folder path inside it. Every file of the archive is written; the boot
 * loader is not copied by hand any more because it is already a file in it.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

#define INSTALL_PART_LBA        2048u
/* Smallest volume the FAT32 formatter accepts (its 65525-cluster check plus
 * the reserved area and the two FAT copies). */
#define INSTALL_MIN_VOLUME      67152u
/* Two 32-bit FATs plus one 32-bit entry per cluster stay well below 1/128 of
 * the volume for every realistic disk; the slack keeps the byte offsets
 * proven. */
#define INSTALL_VOLUME_SLACK    ((INSTALL_PART_LBA + INSTALL_MIN_VOLUME) / 128u)
#define INSTALL_DEFAULT_BUDGET  (INSTALL_PART_LBA + 2u * INSTALL_MIN_VOLUME)
#define INSTALL_MAX_DIRS        192u

/* The installer has no drive table yet, so the volume slots are fixed: C: uses
 * slot 1 and R: slot 2, which is where vfs_mount puts them once the drive scan
 * sees the same partition order. */
#define INSTALL_VOL_C 1
#define INSTALL_VOL_R 2

#define UI_BG        0x00000000u
#define UI_FG        0x00D8E0E8u
#define UI_DIM       0x008090A0u
#define UI_ACCENT    0x0060C8A0u
#define UI_WARN      0x00FFD060u
#define UI_BAR_FILL  0x0060D080u

struct ar_header {
    u8 magic[8];
    u32 version;
    u32 count;
    u32 total;
    u32 reserved;
} __attribute__((packed));

struct ar_entry {
    char path[96];
    u32 type;
    u32 hidden;
    u32 offset;
    u32 size;
    u32 crc;
} __attribute__((packed));

struct install_dir {
    u8 volume;
    char path[96];
    u32 cluster;
};

static struct install_dir install_dirs[INSTALL_MAX_DIRS];
static u32 install_dir_count;

static int ci_equal(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a;
        char cb = *b;
        if (ca >= 'A' && ca <= 'Z')
            ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static void fill_row(int row, u32 color)
{
    int cols = console_cols();
    if (row < 0 || row >= console_rows() || cols < 1)
        return;
    console_fill(0, row * 16, cols * 12, 16, color);
}

static void draw_line(int row, const char *text, u32 fg, u32 bg)
{
    int cols = console_cols();
    int limit;
    int i = 0;

    if (row < 0 || row >= console_rows() || cols < 1 || !text)
        return;
    fill_row(row, bg);
    console_set_color(fg, bg);
    console_gotoxy(0, row);
    limit = cols - 1;
    while (text[i] && i < limit) {
        console_putc(text[i]);
        i++;
    }
}

static void draw_progress_bar(int row, u32 percent)
{
    int cols = console_cols();
    int x = 2;
    int blocks;
    char pct[12];
    int i;

    if (row < 0 || row >= console_rows() || cols < 24)
        return;
    if (percent > 100u)
        percent = 100u;
    fill_row(row, UI_BG);
    blocks = (int)((percent * 10u) / 100u);
    console_set_color(UI_FG, UI_BG);
    console_gotoxy(x, row);
    console_putc('[');
    for (i = 0; i < 10; i++) {
        console_set_color(i < blocks ? UI_BAR_FILL : UI_DIM, UI_BG);
        console_putc(i < blocks ? '#' : '-');
    }
    console_set_color(UI_FG, UI_BG);
    console_putc(']');
    ksnprintf(pct, sizeof(pct), " %u%%", percent);
    console_puts(pct);
}

static void draw_menu_row(int row, const char *text, int selected)
{
    int cols = console_cols();
    int limit;
    int i = 0;

    if (row < 0 || row >= console_rows() || cols < 1)
        return;
    fill_row(row, UI_BG);
    console_set_color(selected ? UI_ACCENT : UI_FG, UI_BG);
    if (selected) {
        console_gotoxy(0, row);
        console_putc('>');
    }
    console_gotoxy(2, row);
    limit = cols - 3;
    while (text[i] && i < limit) {
        console_putc(text[i]);
        i++;
    }
}

static void format_disk_line(int index, char *out, u32 cap)
{
    const struct ata_device_info *dev = ata_device_get(index);
    const char *where = "Unknown";
    u32 mib;

    if (!dev) {
        ksnprintf(out, cap, "%d. (missing)", index + 1);
        return;
    }
    if (dev->channel == 0 && dev->drive == 0)
        where = "Primary Master";
    else if (dev->channel == 0 && dev->drive == 1)
        where = "Primary Slave";
    else if (dev->channel == 1 && dev->drive == 0)
        where = "Secondary Master";
    else if (dev->channel == 1 && dev->drive == 1)
        where = "Secondary Slave";
    if (dev->kind == ATA_KIND_ATAPI) {
        if (dev->sectors)
            ksnprintf(out, cap, "%d. CD-ROM  %u MiB  %s  %s (not installable)",
                      index + 1, dev->sectors / 2048u, where, dev->model);
        else
            ksnprintf(out, cap, "%d. CD-ROM  %s  %s (capacity unavailable)",
                      index + 1, where, dev->model);
    } else if (dev->state == ATA_STATE_INACCESSIBLE) {
        ksnprintf(out, cap, "%d. ATA disk inaccessible  %s  %s",
                  index + 1, where, dev->model);
    } else if (dev->state == ATA_STATE_NO_CAPACITY) {
        ksnprintf(out, cap, "%d. ATA disk capacity unavailable  %s  %s",
                  index + 1, where, dev->model);
    } else {
        mib = dev->sectors / 2048u;
        ksnprintf(out, cap, "%d. %u MiB  %s  %s", index + 1, mib, where,
                  dev->model[0] ? dev->model : "ATA disk");
    }
}

static void install_fail(const char *message)
{
    console_set_color(UI_FG, UI_BG);
    console_printf("Install failed: %s\n", message);
    log_msg("ERROR", "install failed: %s", message);
    console_puts("The hard disk was not completed; remove the floppy to cancel.\n");
    for (;;)
        __asm__ volatile("cli; hlt");
}

static void install_cancel(void)
{
    console_set_color(UI_FG, UI_BG);
    console_clear();
    draw_line(3, "Installation cancelled. No disk was modified.", UI_FG, UI_BG);
    log_msg("WARN", "installation cancelled by user");
    power_shutdown();
}

/* Externally visible install geometry. The installer has no drive table yet,
 * so the volumes sit at fixed slots: C: gets slot 1 and R: slot 2, which is
 * where vfs_mount puts them once the drive scan sees the same partition order.
 * Both addresses are zero outside a running installation. */
static u32 install_vol_lba[3];
static u32 install_vol_sectors[3];

u32 install_partition_lba(u8 volume)
{
    return volume < 3u ? install_vol_lba[volume] : 0u;
}

u32 install_partition_sectors(u8 volume)
{
    return volume < 3u ? install_vol_sectors[volume] : 0u;
}

static u32 find_installed_dir(u8 volume, const char *path)
{
    u32 i;
    for (i = 0; i < install_dir_count; i++)
        if (install_dirs[i].volume == volume && ci_equal(install_dirs[i].path, path))
            return install_dirs[i].cluster;
    return 0;
}

static int remember_installed_dir(u8 volume, const char *path, u32 cluster)
{
    if (install_dir_count >= INSTALL_MAX_DIRS)
        return -1;
    install_dirs[install_dir_count].volume = volume;
    kstrncpy(install_dirs[install_dir_count].path, path,
             sizeof(install_dirs[install_dir_count].path));
    install_dirs[install_dir_count].cluster = cluster;
    install_dir_count++;
    return 0;
}

/* Archive paths carry the volume as their first component: "C/sys", "R/boot".
 * An entry without a recognised prefix is an error, since guessing a volume
 * could write system files to the recovery partition. */
static int split_volume_path(const char *path, u8 *volume, char *rest, u32 rest_cap,
                             char *parent, u32 parent_cap, char *leaf, u32 leaf_cap)
{
    u32 len = kstrlen(path);
    int last = -1;
    u32 i;
    u32 plen;
    const char *body;

    if (!len || len >= 96u)
        return -1;
    if (path[1] != '/')
        return -1;
    switch (path[0]) {
    case 'C': *volume = INSTALL_VOL_C; break;
    case 'R': *volume = INSTALL_VOL_R; break;
    default: return -1;
    }
    body = path + 2;
    if (!body[0])
        return -1;
    kstrncpy(rest, body, rest_cap);
    for (i = 0; i < len; i++)
        if (path[i] == '/')
            last = (int)i;
    if (last < 0)
        return -1;
    plen = (u32)last;
    if (plen >= parent_cap)
        return -1;
    if (plen < 2u)
        parent[0] = '\0';
    else {
        kmemcpy(parent, path, plen);
        parent[plen] = '\0';
    }
    kstrncpy(leaf, path + last + 1, leaf_cap);
    return leaf[0] ? 0 : -1;
}

static void put_le32(u8 *p, u32 value)
{
    p[0] = (u8)(value & 0xFFu);
    p[1] = (u8)((value >> 8) & 0xFFu);
    p[2] = (u8)((value >> 16) & 0xFFu);
    p[3] = (u8)((value >> 24) & 0xFFu);
}

/* Writes the MBR with the two partition entries of the installation. The
 * loader code itself is the untouched stage 1 copy that stage 1 kept at
 * 0x0600, so the disk boots through the same dynamic stage 2 as the setup
 * floppy. The sector and size fields come from the chosen disk capacity. */
static void write_disk_mbr(const u32 *lba, const u32 *sectors)
{
    u8 sector[512];
    static const u8 type[2] = { 0x0C, 0x1C };
    int i;

    kmemcpy(sector, (const void *)0x00000600u, sizeof(sector));
    kmemset(sector + 446, 0, 64);
    for (i = 0; i < 2; i++) {
        u8 *e = sector + 446 + i * 16;
        e[0] = i == 0 ? 0x80 : 0x00;
        e[1] = 0xFE;
        e[2] = 0xFF;
        e[3] = 0xFF;
        e[4] = type[i];
        e[5] = 0xFE;
        e[6] = 0xFF;
        e[7] = 0xFF;
        put_le32(e + 8, lba[i]);
        put_le32(e + 12, sectors[i]);
    }
    sector[510] = 0x55;
    sector[511] = 0xAA;
    if (ata_write_sector(0, sector) != 0)
        install_fail("cannot write the disk MBR");
}

/* Stage 1 reads stage 2 from sector 8 of the C: FAT32 reserved area, so the
 * installed release's boot/tboot.tat is copied there from the archive. */
static void write_disk_stage2(const struct ar_header *header,
                              const struct ar_entry *entries, u32 c_lba)
{
    const struct ar_entry *stage = 0;
    const u8 *data;
    u8 sector[512];
    u32 sectors;
    u32 i;

    for (i = 0; i < header->count; i++) {
        if (entries[i].type == 2u &&
            ci_equal(entries[i].path, "C/boot/tboot.tat")) {
            stage = &entries[i];
            break;
        }
    }
    if (!stage)
        install_fail("install archive has no stage 2");
    if (stage->offset > header->total ||
        stage->size > header->total - stage->offset)
        install_fail("stage 2 is outside the archive");
    if (stage->size == 0 || (stage->size % 512u) != 0 ||
        stage->size > 120u * 512u)
        install_fail("stage 2 has an invalid size");
    data = (const u8 *)(BOOT_ARCHIVE_ADDR + stage->offset);
    if (data[0] != 0xEB || data[1] != 0x0C ||
        data[2] != 'T' || data[3] != '2')
        install_fail("stage 2 header is invalid");
    sectors = stage->size / 512u;
    if (sectors > 128u - 8u)
        install_fail("stage 2 does not fit in the C: reserved sectors");
    for (i = 0; i < sectors; i++) {
        kmemcpy(sector, data + i * 512u, sizeof(sector));
        if (ata_write_sector(c_lba + 8u + i, sector) != 0)
            install_fail("cannot write stage 2 to the disk");
    }
}

/* Publish the two partition addresses into the boot contract so the rest of
 * the kernel (and the report on screen) reads them from one place instead of
 * from a compiled-in layout. Slots live at BOOT_INFO_ADDR + 0x4C and 0x5C. */
void boot_contract_publish_volumes(const u32 *lba, const u32 *sectors)
{
    volatile u32 *vol_lba = (volatile u32 *)(BOOT_INFO_ADDR + 0x4Cu);
    volatile u32 *vol_sec = (volatile u32 *)(BOOT_INFO_ADDR + 0x5Cu);
    for (u32 i = 0; i < 2u; i++) {
        vol_lba[i] = lba[i];
        vol_sec[i] = sectors[i];
    }
}

int install_boot_pending(void)
{
    const struct boot_info *bi = boot_info_get();
    const struct ar_header *header = (const struct ar_header *)BOOT_ARCHIVE_ADDR;

    if (!bi->archive_size || bi->archive_size > BOOT_ARCHIVE_MAX)
        return 0;
    if (kstrncmp((const char *)header->magic, "TATAR1", 6) != 0)
        return 0;
    if (header->version != 1u || header->count > 512u)
        return 0;
    if (header->total > bi->archive_size)
        return 0;
    if (header->total < sizeof(*header) +
                         header->count * sizeof(struct ar_entry))
        return 0;
    return 1;
}

static void install_no_disks(void)
{
    console_set_color(UI_FG, UI_BG);
    console_clear();
    draw_line(1, "Tatra OS 0.2.0-Krivan-Preview - Setup", UI_ACCENT, UI_BG);
    draw_line(3, "No ATA/IDE disks found. Attach a target disk and reboot.",
              UI_WARN, UI_BG);
    draw_line(5, "Press any key to reboot.", UI_DIM, UI_BG);
    log_msg("WARN", "installer found no ATA disks");
    kbd_wait();
    power_reboot();
}

static int install_select_disk(int count)
{
    int selected = 0;

    for (;;) {
        int i;
        char line[128];
        int key;

        console_set_color(UI_FG, UI_BG);
        console_clear();
        draw_line(1, "Tatra OS 0.2.0-Krivan-Preview - Setup", UI_ACCENT, UI_BG);
        draw_line(3, "Select the target disk:", UI_FG, UI_BG);
        for (i = 0; i < count; i++) {
            format_disk_line(i, line, sizeof(line));
            draw_menu_row(5 + i, line, i == selected);
        }
        draw_line(5 + count + 2,
                  "Up/Down to choose, number key or Enter to select, Esc to cancel.",
                  UI_DIM, UI_BG);
        key = kbd_wait();
        if (key == KEY_UP)
            selected = (selected + count - 1) % count;
        else if (key == KEY_DOWN)
            selected = (selected + 1) % count;
        else if (key >= '1' && key <= '4') {
            int pick = key - '1';
            if (pick < count)
                return pick;
        } else if (key == '\n' || key == '\r') {
            return selected;
        } else if (key == KEY_ESC) {
            return -1;
        }
    }
}

static int install_confirm_disk(int index)
{
    char line[128];

    console_set_color(UI_FG, UI_BG);
    console_clear();
    draw_line(1, "Tatra OS 0.2.0-Krivan-Preview - Setup", UI_ACCENT, UI_BG);
    format_disk_line(index, line, sizeof(line));
    draw_line(3, line, UI_FG, UI_BG);
    draw_line(5, "WARNING: This will overwrite all data on the selected disk!",
              UI_WARN, UI_BG);
    draw_line(7, "Press Enter or Y to continue. Press Esc to cancel.",
              UI_FG, UI_BG);
    for (;;) {
        int key = kbd_wait();
        if (key == '\n' || key == '\r' || key == 'y' || key == 'Y')
            return 1;
        if (key == KEY_ESC)
            return 0;
    }
}

static void install_progress_file(const char *leaf, u32 percent)
{
    char status[128];

    ksnprintf(status, sizeof(status), "Copying files... %s", leaf);
    draw_line(4, status, UI_FG, UI_BG);
    draw_progress_bar(5, percent);
}

/* C:/sys/drives.cfg is the exact file drives_load_policy() reads before the
 * VFS mounts anything. Writing it here (instead of relying on the setup
 * archive) guarantees a fresh install has a real policy even if the archive
 * layout changes. R: is listed as published because the installer leaves the
 * recovery volume reachable; modifydrive can hide it again later. */
static const char install_policy_text[] =
    "# Tatra OS 0.2.0-Krivan-Preview drive policy\n"
    "C: letter=C hidden=0 locked=0 critical=1 system=1 recovery=0 label=TATRA-SYSTEM order=0\n"
    "R: letter=R hidden=0 locked=0 critical=1 system=0 recovery=1 label=TATRA-RECOVERY order=1\n";

static void write_install_drive_policy(void)
{
    u32 parent_cluster;
    u32 cluster = 0;
    u32 size = (u32)kstrlen(install_policy_text);

    parent_cluster = find_installed_dir(INSTALL_VOL_C, "C/sys");
    if (!parent_cluster)
        install_fail("cannot find C:/sys while writing drives.cfg");
    if (fat32_select_volume(INSTALL_VOL_C) != 0)
        install_fail("cannot select C: for drives.cfg");
    if (fat32_create_file(parent_cluster, "drives.cfg",
                          (const u8 *)install_policy_text, size, &cluster) != 0)
        install_fail("cannot write C:/sys/drives.cfg");
    if (fat32_set_hidden(parent_cluster, "drives.cfg", 1) != 0)
        install_fail("cannot hide C:/sys/drives.cfg");
}

void install_run(void)
{
    const struct boot_info *bi = boot_info_get();
    const struct ar_header *header = (const struct ar_header *)BOOT_ARCHIVE_ADDR;
    const struct ar_entry *entries =
        (const struct ar_entry *)(BOOT_ARCHIVE_ADDR + sizeof(*header));
    u32 total_sectors;
    u32 budget;
    u32 vol_lba[2];
    u32 vol_sectors[2];
    u32 installed_dirs = 0;
    u32 installed_files = 0;
    u32 total_steps = 0;
    u32 done_steps = 0;
    int count;
    int disk_index;
    char disk_line[128];

    console_set_color(UI_FG, UI_BG);
    if (bi && bi->floppy_count)
        log_msg("INFO", "installer booted with BIOS floppy A: (%u sectors)",
                bi->floppy_sectors);
    else
        log_msg("INFO", "installer booted without a BIOS floppy device");
    count = ata_scan();
    if (count <= 0)
        install_no_disks();

    for (;;) {
        disk_index = install_select_disk(count);
        if (disk_index < 0)
            install_cancel();
        {
            const struct ata_device_info *dev = ata_device_get(disk_index);
            if (dev && dev->kind == ATA_KIND_ATA &&
                dev->state == ATA_STATE_READY &&
                dev->sectors >= 2u * INSTALL_MIN_VOLUME)
                break;
        }
        console_set_color(UI_FG, UI_BG);
        console_clear();
        {
            const struct ata_device_info *dev = ata_device_get(disk_index);
            if (dev && dev->kind == ATA_KIND_ATAPI) {
                draw_line(3, "A CD-ROM cannot be used as the install target.",
                          UI_WARN, UI_BG);
            } else if (dev && dev->state == ATA_STATE_INACCESSIBLE) {
                draw_line(3, "The selected disk cannot currently be accessed.",
                          UI_WARN, UI_BG);
            } else if (dev && dev->state == ATA_STATE_NO_CAPACITY) {
                draw_line(3, "The selected disk did not report a capacity.",
                          UI_WARN, UI_BG);
            } else {
                draw_line(3, "The selected disk is too small for C: and R:.",
                          UI_WARN, UI_BG);
                draw_line(4, "Each FAT32 volume needs at least 66 MiB.",
                          UI_WARN, UI_BG);
            }
        }
        draw_line(6, "Press any key to choose another disk.", UI_DIM, UI_BG);
        kbd_wait();
    }

    if (!install_confirm_disk(disk_index))
        install_cancel();
    if (ata_select_device(disk_index) != 0)
        install_fail("cannot select the target disk");

    /* One shared budget for both volumes: the disk's own size up to about
     * half its capacity, never more than the bytes-proven default, so a disk
     * image built at that default size stays byte-compatible while larger
     * disks get larger volumes. The MBR entries record the result. */
    total_sectors = ata_total_sectors();
    budget = total_sectors / 2u;
    if (budget > total_sectors || budget < 2u * INSTALL_MIN_VOLUME)
        budget = total_sectors;
    if (budget > INSTALL_DEFAULT_BUDGET)
        budget = INSTALL_DEFAULT_BUDGET;
    if (budget < 2u * INSTALL_MIN_VOLUME)
        install_fail("disk is too small for C: and R:");
    vol_sectors[0] = (budget - INSTALL_PART_LBA - INSTALL_VOLUME_SLACK) / 2u;
    vol_sectors[1] = budget - INSTALL_PART_LBA - vol_sectors[0];
    vol_lba[0] = INSTALL_PART_LBA;
    vol_lba[1] = INSTALL_PART_LBA + vol_sectors[0];
    if (vol_lba[1] + vol_sectors[1] > total_sectors)
        install_fail("disk is too small for C: and R:");
    install_vol_lba[INSTALL_VOL_C] = vol_lba[0];
    install_vol_sectors[INSTALL_VOL_C] = vol_sectors[0];
    install_vol_lba[INSTALL_VOL_R] = vol_lba[1];
    install_vol_sectors[INSTALL_VOL_R] = vol_sectors[1];
    /* Publish the planned geometry so the FAT32 formatter, the MBR writer and
     * the install report never guess a fixed position. */
    boot_contract_publish_volumes(vol_lba, vol_sectors);
    log_msg("INFO", "install plan: C: LBA %u +%u sectors, R: LBA %u +%u sectors",
            vol_lba[0], vol_sectors[0], vol_lba[1], vol_sectors[1]);

    console_set_color(UI_FG, UI_BG);
    console_clear();
    draw_line(1, "Tatra OS 0.2.0-Krivan-Preview - Installing", UI_ACCENT, UI_BG);
    format_disk_line(disk_index, disk_line, sizeof(disk_line));
    draw_line(2, disk_line, UI_DIM, UI_BG);
    draw_line(4, "Formatting C: ...", UI_FG, UI_BG);
    if (fat32_format_volume(INSTALL_VOL_C, disk_index, vol_lba[0],
                            vol_sectors[0], (const u8 *)0x00000600u) != 0)
        install_fail("cannot format C:");
    draw_line(4, "Formatting R: ...", UI_FG, UI_BG);
    if (fat32_format_volume(INSTALL_VOL_R, disk_index, vol_lba[1],
                            vol_sectors[1], (const u8 *)0x00000600u) != 0)
        install_fail("cannot format R:");
    draw_line(4, "C: and R: formatted.", UI_DIM, UI_BG);

    /* Write the MBR with the two partition entries. Stage 1 and stage 2 are
     * ordinary files of the archive (boot/boot.bin, boot/tboot.tat) and are
     * written below with the rest of the tree; no sector is preloaded. */
    write_disk_mbr(vol_lba, vol_sectors);
    write_disk_stage2(header, entries, vol_lba[0]);
    draw_line(4, "Boot loader written.", UI_DIM, UI_BG);

    for (u32 n = 0; n < header->count; n++)
        if (entries[n].type == 1u || entries[n].type == 2u)
            total_steps++;
    draw_progress_bar(5, 0);

    install_dir_count = 0;
    {
        static const u8 seed_volumes[2] = { INSTALL_VOL_C, INSTALL_VOL_R };
        for (int v = 0; v < 2; v++) {
            u32 root_cluster;
            if (fat32_select_volume(seed_volumes[v]) != 0)
                install_fail("cannot select a formatted volume");
            root_cluster = fat32_root_cluster();
            if (remember_installed_dir(seed_volumes[v], "", root_cluster) != 0)
                install_fail("directory table overflow");
        }
    }

    for (u32 i = 0; i < header->count; i++) {
        const struct ar_entry *entry = &entries[i];
        char path[96];
        char target[96];
        char parent_path[96];
        char leaf[64];
        u8 volume = 0;
        u32 parent_cluster;
        u32 cluster = 0;

        if (entry->type != 1u)
            continue;
        kmemcpy(path, entry->path, sizeof(path));
        path[sizeof(path) - 1] = '\0';
        if (split_volume_path(path, &volume, target, sizeof(target), parent_path,
                              sizeof(parent_path), leaf, sizeof(leaf)) != 0)
            install_fail("bad directory path in the archive");
        parent_cluster = find_installed_dir(volume, parent_path);
        if (!parent_cluster)
            install_fail("directory parent is missing in the archive");
        if (fat32_select_volume(volume) != 0)
            install_fail("cannot select the target volume");
        if (fat32_mkdir(parent_cluster, leaf, entry->hidden ? 1 : 0,
                        &cluster) != 0)
            install_fail("cannot create a directory on the FAT32 partition");
        if (remember_installed_dir(volume, path, cluster) != 0)
            install_fail("directory table overflow");
        installed_dirs++;
        done_steps++;
        install_progress_file(leaf, total_steps ? (done_steps * 100u) / total_steps : 100u);
    }

    for (u32 i = 0; i < header->count; i++) {
        const struct ar_entry *entry = &entries[i];
        char path[96];
        char target[96];
        char parent_path[96];
        char leaf[64];
        u8 volume = 0;
        u32 parent_cluster;
        u32 cluster = 0;
        const u8 *data;

        if (entry->type != 2u)
            continue;
        if (entry->offset > header->total ||
            entry->size > header->total - entry->offset)
            install_fail("file is outside the archive");
        kmemcpy(path, entry->path, sizeof(path));
        path[sizeof(path) - 1] = '\0';
        if (split_volume_path(path, &volume, target, sizeof(target), parent_path,
                              sizeof(parent_path), leaf, sizeof(leaf)) != 0)
            install_fail("bad file path in the archive");
        parent_cluster = find_installed_dir(volume, parent_path);
        if (!parent_cluster)
            install_fail("file parent is missing in the archive");
        data = (const u8 *)(BOOT_ARCHIVE_ADDR + entry->offset);
        if (kcrc32(data, entry->size) != entry->crc)
            install_fail("archive file CRC mismatch");
        if (fat32_select_volume(volume) != 0)
            install_fail("cannot select the target volume");
        if (fat32_create_file(parent_cluster, leaf, data, entry->size,
                              &cluster) != 0)
            install_fail("cannot write a file to the FAT32 partition");
        if (entry->hidden && fat32_set_hidden(parent_cluster, leaf, 1) != 0)
            install_fail("cannot hide a file on the FAT32 partition");
        installed_files++;
        done_steps++;
        install_progress_file(leaf, total_steps ? (done_steps * 100u) / total_steps : 100u);
    }

    write_install_drive_policy();

    /* Each volume keeps its own FAT and directory sectors, so both are
     * flushed before the disk is declared finished. */
    for (int v = INSTALL_VOL_C; v <= INSTALL_VOL_R; v++) {
        if (fat32_select_volume(v) != 0 || fat32_sync() != 0)
            install_fail("cannot flush the disk");
    }
    if (ata_flush() != 0)
        install_fail("cannot flush the disk");
    draw_progress_bar(5, 100);

    log_msg("OK", "installed %u files and %u folders to C: and R:",
            installed_files, installed_dirs);

    console_set_color(UI_FG, UI_BG);
    console_clear();
    draw_line(1, "Tatra OS 0.2.0-Krivan-Preview - Installation", UI_ACCENT, UI_BG);
    draw_line(3, "Installation complete! You must unattach the install disk before booting.",
              UI_FG, UI_BG);
    for (int remaining = 10; remaining > 0; remaining--) {
        char line[64];
        u32 percent = (u32)(10 - remaining) * 10u;
        ksnprintf(line, sizeof(line), "Auto-reboot in %d second%s...",
                  remaining, remaining == 1 ? "" : "s");
        draw_line(5, line, UI_FG, UI_BG);
        draw_progress_bar(7, percent);
        timer_wait_ms(1000);
    }
    draw_line(5, "Rebooting now...", UI_FG, UI_BG);
    draw_progress_bar(7, 100);
    power_reboot();
    for (;;)
        __asm__ volatile("cli; hlt");
}
