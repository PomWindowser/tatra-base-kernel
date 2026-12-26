/*
 * drives.c - Storage inventory, drive letters and hidden/locked policy.
 *
 * The primary ATA disk's first FAT32 partition is C: and the second
 * (partition type 0x1C, hidden FAT32) is the recovery volume R:. Any further
 * partitions and ATA disks receive the next free letters, detected floppies are A: and
 * ATAPI drives are listed as CD-ROM. R: is never handed out to other devices.
 *
 * Hidden and locked volumes stay out of normal path resolution and out of
 * drivescan listings; modifydrive -nh publishes R:, modifydrive -h hides it
 * again, and the boot integrity gate and recovery menu reach R: through the
 * VFS internal flag instead of changing the policy. Every change is written to
 * C:/sys/drives.cfg so the next boot starts from the same state.
 *
 * The policy file is read before the VFS mounts anything, using a tiny raw
 * FAT32 read of C: so the configured letter mapping and mount order are in
 * place when the roots are created. The on-disk label and flags are the only
 * source of the hidden/system state; partition types and drive names never
 * imply a visibility tag.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

#define DRIVE_POLICY_FILE "C:/sys/drives.cfg"
/* Flags a policy file is allowed to change. Hardware detection still owns the
 * removable bit, and R: always keeps its recovery/critical identity. */
#define DRIVE_CONFIG_FLAGS (TAT_DRIVE_HIDDEN | TAT_DRIVE_LOCKED | TAT_DRIVE_CRITICAL | \
                            TAT_DRIVE_SYSTEM | TAT_DRIVE_RECOVERY)
#define DRIVE_POLICY_MAX 2048

struct drive_policy_entry {
    char source;
    char letter;
    int has_letter;
    char label[32];
    int has_label;
    u32 flags;
    u32 mask;
    int has_flags;
    int order;
    int has_order;
};

static struct drive_info drives[DRIVE_MAX];
static int drive_count;
static int recovery_visible;
static int drives_loaded;
static int policy_missing;

static int letter_used(char letter)
{
    int i;
    for (i = 0; i < drive_count; i++)
        if (drives[i].letter == letter)
            return 1;
    return 0;
}

static char next_letter(void)
{
    char c;
    for (c = 'C'; c <= 'Z'; c++) {
        if (c == 'R')
            continue;
        if (!letter_used(c))
            return c;
    }
    return 0;
}

static struct drive_info *add_drive(char letter, const char *kind)
{
    struct drive_info *d;
    if (drive_count >= DRIVE_MAX || letter_used(letter))
        return 0;
    d = &drives[drive_count++];
    kmemset(d, 0, sizeof(*d));
    d->letter = letter;
    d->source_letter = letter;
    d->present = 1;
    d->fat_volume = -1;
    d->ata_device = -1;
    kstrncpy(d->kind, kind ? kind : "Storage", sizeof(d->kind));
    return d;
}

static int is_fat_partition(u8 type)
{
    return type == 0x0Bu || type == 0x0Cu || type == 0x1Cu;
}

/* Partition scanning, MBR FAT32 partitions first, then one entry per ATAPI
 * device. The ATAPI pass runs even when the disk has no MBR so an optical
 * drive on a secondary channel still appears in drivescan. */
static void scan_ata_disk(int dev_index, int primary)
{
    u8 mbr[512];
    int part;
    int ordinal = 0;
    int found = 0;
    const struct ata_device_info *info = ata_device_get(dev_index);

    if (info && info->kind == ATA_KIND_ATAPI) {
        char letter = next_letter();
        struct drive_info *d;
        if (letter) {
            d = add_drive(letter, "CD-ROM (ATAPI)");
            if (d) {
                d->ata_device = dev_index;
                d->flags |= TAT_DRIVE_REMOVABLE;
                d->sectors = info->sectors;
                kstrncpy(d->label, info->model, sizeof(d->label));
            }
        }
        return;
    }

    if (ata_select_device(dev_index) != 0)
        return;
    if (info->state == ATA_STATE_READY && ata_read_sector(0, mbr) == 0 &&
        mbr[510] == 0x55 && mbr[511] == 0xAA) {
    for (part = 0; part < 4; part++) {
        const u8 *e = mbr + 446 + part * 16;
        u8 type = e[4];
        u32 lba;
        u32 sectors;
        struct drive_info *d;
        char letter;
        char kind[24];

        if (!is_fat_partition(type))
            continue;
        lba = (u32)e[8] | ((u32)e[9] << 8) | ((u32)e[10] << 16) | ((u32)e[11] << 24);
        sectors = (u32)e[12] | ((u32)e[13] << 8) | ((u32)e[14] << 16) | ((u32)e[15] << 24);
        if (!lba || !sectors)
            continue;
        found = 1;
        if (primary) {
            if (ordinal == 0) letter = 'C';
            else if (ordinal == 1) letter = 'R';
            else letter = next_letter();
        } else {
            letter = next_letter();
        }
        ordinal++;
        if (!letter)
            break;
        /* Partition type 0x1C only marks the recovery volume in the MBR. The
         * hidden/locked state lives in the drive flags so modifydrive can
         * publish R: without leaving a stale "(hidden)" word in its type. */
        ksnprintf(kind, sizeof(kind), "HDD FAT32");
        d = add_drive(letter, kind);
        if (!d)
            break;
        d->ata_device = dev_index;
        d->partition_type = type;
        d->part_lba = lba;
        d->part_sectors = sectors;
        d->sectors = sectors;
        if (letter == 'R') {
            d->flags |= TAT_DRIVE_HIDDEN | TAT_DRIVE_LOCKED | TAT_DRIVE_CRITICAL |
                        TAT_DRIVE_RECOVERY;
            kstrncpy(d->label, "TATRA-RECOVERY", sizeof(d->label));
        } else if (letter == 'C') {
            d->flags |= TAT_DRIVE_CRITICAL | TAT_DRIVE_SYSTEM;
            kstrncpy(d->label, "TATRA-SYSTEM", sizeof(d->label));
        }
    }
    }

    /* Keep detected disks visible even when the partition format is not one
     * Tatra mounts, or when IDENTIFY/read access failed. They are hardware,
     * but must not be mistaken for mounted FAT volumes. */
    if (!found) {
        char letter = primary ? 'C' : next_letter();
        struct drive_info *d;
        const char *kind = info->state == ATA_STATE_INACCESSIBLE ?
                           "ATA inaccessible" :
                           info->state == ATA_STATE_NO_CAPACITY ?
                           "ATA no capacity" : "ATA unsupported";
        if (!letter || letter_used(letter))
            letter = next_letter();
        d = letter ? add_drive(letter, kind) : 0;
        if (d) {
            d->ata_device = dev_index;
            d->sectors = info->sectors;
            kstrncpy(d->label, info->model, sizeof(d->label));
        }
    }
}

void drives_init(void)
{
    int dev;
    int boot_dev = 0;
    const struct boot_info *bi;

    kmemset(drives, 0, sizeof(drives));
    drive_count = 0;
    recovery_visible = 0;
    drives_loaded = 0;

    /* BIOS equipment data distinguishes an installed floppy drive from the
     * traditional A: letter. Do not invent a volume when none is present. */
    bi = boot_info_get();
    if (bi && bi->floppy_count) {
        log_msg("INFO", "BIOS floppy detected: %u drive(s), %u sectors",
                bi->floppy_count, bi->floppy_sectors);
        struct drive_info *floppy = add_drive('A', "BIOS Floppy");
        if (floppy) {
            floppy->flags |= TAT_DRIVE_REMOVABLE;
            floppy->sectors = bi->floppy_sectors;
            kstrncpy(floppy->label, "FLOPPY", sizeof(floppy->label));
        }
    } else {
        log_msg("INFO", "BIOS reports no floppy drive");
    }

    if (ata_scan() <= 0)
        return;

    for (dev = 0; dev < ata_device_count(); dev++) {
        const struct ata_device_info *info = ata_device_get(dev);
        if (info && bi && info->bios_drive == bi->boot_drive)
            boot_dev = dev;
    }
    for (dev = 0; dev < ata_device_count(); dev++)
        scan_ata_disk(dev, dev == boot_dev);

    /* If the boot device was not resolved, fall back to the first ATA disk
     * carrying a FAT32 partition. */
    if (!letter_used('C') && ata_device_count() > 0)
        scan_ata_disk(0, 1);
}

int drives_count(void)
{
    return drive_count;
}

struct drive_info *drives_get(int index)
{
    if (index < 0 || index >= drive_count)
        return 0;
    return &drives[index];
}

struct drive_info *drives_find_letter(char letter)
{
    int i;
    if (letter >= 'a' && letter <= 'z')
        letter = (char)(letter - 'a' + 'A');
    for (i = 0; i < drive_count; i++)
        if (drives[i].letter == letter)
            return &drives[i];
    return 0;
}

struct drive_info *drives_find(const char *path_or_letter)
{
    if (!path_or_letter || !path_or_letter[0])
        return 0;
    if (path_or_letter[1] == ':' && path_or_letter[2] == '\0')
        return drives_find_letter(path_or_letter[0]);
    if (path_or_letter[1] == ':' && path_or_letter[2] == '/')
        return drives_find_letter(path_or_letter[0]);
    return 0;
}

int drives_recovery_index(void)
{
    int i;
    for (i = 0; i < drive_count; i++)
        if (drives[i].flags & TAT_DRIVE_RECOVERY)
            return i;
    return -1;
}

/* Normal-mode access. Hidden and locked volumes stay closed for everybody
 * until modifydrive -nh publishes them; an administrator account is not an
 * exemption, because R: must never become reachable by accident. */
int drives_letter_accessible(char letter)
{
    struct drive_info *d = drives_find_letter(letter);
    if (!d || !d->present)
        return 0;
    if (d->fat_volume >= 0 && !d->mounted)
        return 0;
    if ((d->flags & (TAT_DRIVE_HIDDEN | TAT_DRIVE_LOCKED)) && !recovery_visible)
        return 0;
    return 1;
}

void drives_set_recovery_visible(int on)
{
    recovery_visible = on ? 1 : 0;
}

int drives_set_flag(char letter, u32 flags, int on)
{
    struct drive_info *d = drives_find_letter(letter);
    if (!d)
        return -1;
    if (on)
        d->flags |= flags;
    else
        d->flags &= ~flags;
    return 0;
}

int drives_is_critical(char letter)
{
    struct drive_info *d = drives_find_letter(letter);
    return d ? ((d->flags & (TAT_DRIVE_CRITICAL | TAT_DRIVE_SYSTEM |
                             TAT_DRIVE_RECOVERY)) != 0) : 1;
}

const char *drives_kind_name(int flags)
{
    if (flags & TAT_DRIVE_RECOVERY)
        return "Recovery FAT32";
    if (flags & TAT_DRIVE_REMOVABLE)
        return "Removable";
    return "FAT32 storage";
}

static void sanitize_label(const char *src, char *out, usize cap)
{
    usize i = 0;
    if (!out || !cap)
        return;
    while (src && src[i] && i + 1u < cap) {
        char c = src[i];
        out[i] = (c == ' ' || c == '\t' || c == '\r' || c == '\n') ? '_' : c;
        i++;
    }
    out[i] = '\0';
}

/* The policy file is intentionally line-oriented and token-based:
 *   C: letter=C hidden=0 locked=0 critical=1 system=1 recovery=0 label=TATRA-SYSTEM order=0
 *   R: letter=R hidden=0 locked=0 critical=1 system=0 recovery=1 label=TATRA-RECOVERY order=1
 * Older files with just "<letter>: <hex flags>" are still accepted. Labels
 * are written without spaces; the save helper replaces whitespace so a disk
 * model can never break the token stream. */
static void append_policy_text(char *buf, u32 cap, u32 *pos, const char *text)
{
    u32 n;
    if (*pos + 1u >= cap)
        return;
    n = (u32)ksnprintf(buf + *pos, cap - *pos, "%s", text);
    *pos += n;
}

int drives_save_policy(void)
{
    char buf[DRIVE_POLICY_MAX];
    const char *path = boot_config_drives_path();
    u32 pos = 0;
    int i;
    int rc;
    int saved_internal = vfs_internal_mode();

    if (!path || !path[0])
        path = DRIVE_POLICY_FILE;

    append_policy_text(buf, sizeof(buf), &pos,
                       "# Tatra OS 0.2.0-Krivan-Preview drive policy\n");
    for (i = 0; i < drive_count && pos + 1u < sizeof(buf); i++) {
        struct drive_info *d = &drives[i];
        char label[32];
        char line[192];
        if (!d->present)
            continue;
        sanitize_label(d->label, label, sizeof(label));
        /* The first column stays the hardware-detected letter so a remap
         * survives a save/load cycle; letter= is the effective mount letter. */
        ksnprintf(line, sizeof(line),
                  "%c: letter=%c hidden=%u locked=%u critical=%u system=%u recovery=%u label=%s order=%u\n",
                  d->source_letter, d->letter,
                  (d->flags & TAT_DRIVE_HIDDEN) ? 1u : 0u,
                  (d->flags & TAT_DRIVE_LOCKED) ? 1u : 0u,
                  (d->flags & TAT_DRIVE_CRITICAL) ? 1u : 0u,
                  (d->flags & TAT_DRIVE_SYSTEM) ? 1u : 0u,
                  (d->flags & TAT_DRIVE_RECOVERY) ? 1u : 0u,
                  label[0] ? label : "UNTITLED", (u32)i);
        append_policy_text(buf, sizeof(buf), &pos, line);
    }
    vfs_set_internal(1);
    rc = vfs_write_file(path, buf, pos, 1);
    vfs_set_internal(saved_internal);
    return rc;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int policy_ci_equal(const char *a, const char *b)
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

static int policy_hex(const char *s, u32 *out)
{
    u32 v = 0;
    int digits = 0;
    if (!s || !s[0])
        return -1;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    while (*s) {
        int h = hex_value(*s++);
        if (h < 0)
            return -1;
        v = (v << 4) | (u32)h;
        digits++;
    }
    if (!digits)
        return -1;
    *out = v;
    return 0;
}

static int policy_bool(const char *s, u32 *out)
{
    if (policy_ci_equal(s, "1") || policy_ci_equal(s, "yes") ||
        policy_ci_equal(s, "on") || policy_ci_equal(s, "true")) {
        *out = 1;
        return 0;
    }
    if (policy_ci_equal(s, "0") || policy_ci_equal(s, "no") ||
        policy_ci_equal(s, "off") || policy_ci_equal(s, "false")) {
        *out = 0;
        return 0;
    }
    return -1;
}

static int policy_decimal(const char *s, int *out)
{
    int v = 0;
    int digits = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        digits++;
        s++;
    }
    if (!digits || *s)
        return -1;
    *out = v;
    return 0;
}

static u32 policy_flag_bit(const char *key)
{
    if (policy_ci_equal(key, "hidden"))
        return TAT_DRIVE_HIDDEN;
    if (policy_ci_equal(key, "locked"))
        return TAT_DRIVE_LOCKED;
    if (policy_ci_equal(key, "critical"))
        return TAT_DRIVE_CRITICAL;
    if (policy_ci_equal(key, "system"))
        return TAT_DRIVE_SYSTEM;
    if (policy_ci_equal(key, "recovery"))
        return TAT_DRIVE_RECOVERY;
    return 0;
}

static int parse_policy_token(struct drive_policy_entry *e, char *token)
{
    char *eq;
    const char *key;
    const char *value;
    u32 number;
    int order;

    eq = token;
    while (*eq && *eq != '=')
        eq++;
    if (!*eq) {
        /* Legacy form: a bare hex flag mask right after the colon. */
        if (policy_hex(token, &number) == 0) {
            e->flags = number;
            e->mask = DRIVE_CONFIG_FLAGS;
            e->has_flags = 1;
        }
        return 0;
    }
    *eq = '\0';
    key = token;
    value = eq + 1;
    if (policy_ci_equal(key, "flags")) {
        if (policy_hex(value, &number) == 0) {
            e->flags = number;
            e->mask = DRIVE_CONFIG_FLAGS;
            e->has_flags = 1;
        }
        return 0;
    }
    if (policy_ci_equal(key, "label")) {
        if (value[0]) {
            kstrncpy(e->label, value, sizeof(e->label));
            e->has_label = 1;
        }
        return 0;
    }
    if (policy_ci_equal(key, "order")) {
        if (policy_decimal(value, &order) == 0) {
            e->order = order;
            e->has_order = 1;
        }
        return 0;
    }
    if (policy_ci_equal(key, "letter")) {
        char c = value[0];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        if (value[0] && !value[1] && c >= 'A' && c <= 'Z') {
            e->letter = c;
            e->has_letter = 1;
        }
        return 0;
    }
    {
        u32 bit = policy_flag_bit(key);
        if (bit && policy_bool(value, &number) == 0) {
            if (number)
                e->flags |= bit;
            else
                e->flags &= ~bit;
            e->mask |= bit;
            e->has_flags = 1;
        }
    }
    return 0;
}

static int parse_policy_line(struct drive_policy_entry *e, char *line)
{
    char *p = line;
    char *token;

    kmemset(e, 0, sizeof(*e));
    e->order = 1000;
    while (*p == ' ' || *p == '\t')
        p++;
    if (!*p || *p == '#')
        return 0;
    if (p[1] != ':')
        return 0;
    e->source = p[0];
    if (e->source >= 'a' && e->source <= 'z')
        e->source = (char)(e->source - 'a' + 'A');
    if (e->source < 'A' || e->source > 'Z')
        return 0;
    e->letter = e->source;
    p += 2;
    while (*p) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        token = p;
        while (*p && *p != ' ' && *p != '\t')
            p++;
        if (*p)
            *p++ = '\0';
        parse_policy_token(e, token);
    }
    return 1;
}

static int parse_policy(const char *text, u32 size,
                        struct drive_policy_entry *entries, int max_entries)
{
    int count = 0;
    u32 pos = 0;

    while (pos < size && count < max_entries) {
        char line[192];
        u32 len = 0;
        while (pos < size && text[pos] != '\n') {
            char c = text[pos++];
            if (c == '\r' || c == '\t')
                c = ' ';
            if (len + 1u < sizeof(line))
                line[len++] = c;
        }
        if (pos < size && text[pos] == '\n')
            pos++;
        line[len] = '\0';
        if (parse_policy_line(&entries[count], line))
            count++;
    }
    return count;
}

static struct drive_policy_entry *policy_entry_for(
    const struct drive_policy_entry *entries, int count, char source)
{
    int i;
    for (i = 0; i < count; i++)
        if (entries[i].source == source)
            return (struct drive_policy_entry *)&entries[i];
    return 0;
}

/* Applies the parsed entries in two phases: first compute target letters and
 * sort keys so a remap can never collide with another volume, then sort the
 * drive table into mount order and commit the new letters. Stable insertion
 * sort keeps detected order for drives without an explicit order token. */
static void apply_drive_policy(const struct drive_policy_entry *entries, int count)
{
    char new_letters[DRIVE_MAX];
    int new_orders[DRIVE_MAX];
    int i;
    int j;
    int pass;

    for (i = 0; i < drive_count; i++) {
        struct drive_info *d = &drives[i];
        int is_recovery = d->source_letter == 'R' ||
                          (d->flags & TAT_DRIVE_RECOVERY);
        struct drive_policy_entry *e =
            policy_entry_for(entries, count, d->source_letter);
        new_letters[i] = d->letter;
        new_orders[i] = i;
        if (!e)
            continue;
        if (e->has_letter && e->letter != d->letter) {
            /* R: is the fixed recovery handle; other volumes may remap, but
             * never onto R: because the recovery gate resolves it by letter. */
            if (is_recovery) {
                log_msg("WARN", "drives.cfg: %c: keeps recovery letter R:",
                        d->source_letter);
            } else if (e->letter == 'R') {
                log_msg("WARN", "drives.cfg: %c: cannot claim reserved R:",
                        d->source_letter);
            } else {
                new_letters[i] = e->letter;
            }
        }
        if (e->has_order)
            new_orders[i] = e->order;
        if (e->has_label)
            kstrncpy(d->label, e->label, sizeof(d->label));
        if (e->has_flags) {
            u32 hardware = d->flags & TAT_DRIVE_REMOVABLE;
            u32 configured = d->flags & DRIVE_CONFIG_FLAGS;
            configured = (configured & ~e->mask) | (e->flags & e->mask);
            if (is_recovery)
                configured |= TAT_DRIVE_CRITICAL | TAT_DRIVE_RECOVERY;
            d->flags = hardware | (configured & DRIVE_CONFIG_FLAGS);
        }
    }

    for (pass = 0; pass < drive_count; pass++) {
        int reverted = 0;
        for (i = 0; i < drive_count; i++) {
            int collision = 0;
            int is_recovery = drives[i].source_letter == 'R' ||
                              (drives[i].flags & TAT_DRIVE_RECOVERY);
            if (new_letters[i] < 'A' || new_letters[i] > 'Z')
                collision = 1;
            if (!is_recovery && new_letters[i] == 'R')
                collision = 1;
            for (j = 0; j < drive_count && !collision; j++) {
                if (j != i && new_letters[j] == new_letters[i])
                    collision = 1;
            }
            if (collision && new_letters[i] != drives[i].letter) {
                log_msg("WARN", "drives.cfg: letter conflict for %c:, keeping %c:",
                        drives[i].letter, drives[i].letter);
                new_letters[i] = drives[i].letter;
                reverted = 1;
            }
        }
        if (!reverted)
            break;
    }
    for (i = 0; i < drive_count; i++)
        drives[i].letter = new_letters[i];

    for (i = 1; i < drive_count; i++) {
        int order = new_orders[i];
        struct drive_info moved = drives[i];
        j = i - 1;
        while (j >= 0 && new_orders[j] > order) {
            drives[j + 1] = drives[j];
            new_orders[j + 1] = new_orders[j];
            j--;
        }
        drives[j + 1] = moved;
        new_orders[j + 1] = order;
    }
}

/* Minimal FAT32 lookup used before the VFS exists: mount C: into scratch
 * volume 0, find sys/drives.cfg and read its bytes. The VFS remounts every
 * volume afterwards, so using slot 0 here has no lasting effect. */
static int read_policy_raw(char *buf, u32 cap)
{
    struct drive_info *c = drives_find_letter('C');
    struct fat32_entry dir;
    struct fat32_entry file;
    u32 root_cluster;

    if (!c || !c->part_lba || !c->part_sectors || c->ata_device < 0)
        return -1;
    if (fat32_mount_volume(0, c->ata_device, c->part_lba, c->part_sectors) != 0)
        return -1;
    if (fat32_select_volume(0) != 0)
        return -1;
    root_cluster = fat32_root_cluster();
    /* fat32_lookup() reports 1 when the entry exists and 0 when it does not. */
    if (fat32_lookup(root_cluster, "sys", &dir) != 1 ||
        !(dir.attr & FAT32_ATTR_DIR))
        return -1;
    if (fat32_lookup(dir.first_cluster, "drives.cfg", &file) != 1)
        return -1;
    if (!file.size || file.size >= cap)
        return -1;
    if (fat32_read_file_data(file.first_cluster, file.size, (u8 *)buf) !=
        (int)file.size)
        return -1;
    buf[file.size] = '\0';
    return (int)file.size;
}

/* Read C:/sys/drives.cfg over the detected defaults. R: keeps its recovery and
 * critical identity no matter what the file says; its hidden/locked bits and
 * label come from the saved policy so a modifydrive from an earlier session
 * survives the next boot. A missing or malformed file is not fatal: the
 * detected drive table stays in place and a warning explains the fallback. */
int drives_load_policy(void)
{
    char buf[DRIVE_POLICY_MAX];
    struct drive_policy_entry entries[DRIVE_MAX];
    int got;
    int count;

    if (drives_loaded)
        return 0;
    drives_loaded = 1;
    policy_missing = 0;
    got = read_policy_raw(buf, sizeof(buf));
    if (got <= 0) {
        policy_missing = 1;
        log_msg("WARN", "C:/sys/drives.cfg is missing or unreadable; using detected drive defaults");
        return -1;
    }
    count = parse_policy(buf, (u32)got, entries, DRIVE_MAX);
    if (count <= 0) {
        policy_missing = 1;
        log_msg("WARN", "C:/sys/drives.cfg has no valid drive entries; using detected drive defaults");
        return -1;
    }
    apply_drive_policy(entries, count);
    log_msg("OK", "drive policy loaded: %d entr%s from C:/sys/drives.cfg",
            count, count == 1 ? "y" : "ies");
    return 0;
}

/* If boot fell back to defaults because drives.cfg was missing, write the
 * table back once the VFS is mounted so later boots and the integrity check
 * see a real policy file. */
int drives_ensure_policy(void)
{
    if (!policy_missing)
        return 0;
    if (drives_save_policy() != 0)
        return -1;
    policy_missing = 0;
    log_msg("OK", "rebuilt %s from the detected drive table", DRIVE_POLICY_FILE);
    return 0;
}

/* Wiping rewrites the FAT32 structures of a FAT32 volume. Critical and system
 * volumes need administrator or sudo authority, and a hidden/locked volume has
 * to be published with modifydrive -nh first so R: can never be formatted by a
 * mistyped command. Removable and optical media are not formatted. */
int drives_wipe(char letter)
{
    struct drive_info *d = drives_find_letter(letter);
    if (!d || !d->mounted || d->fat_volume < 0)
        return -1;
    if (d->flags & (TAT_DRIVE_HIDDEN | TAT_DRIVE_LOCKED))
        return -1;
    if ((d->flags & (TAT_DRIVE_CRITICAL | TAT_DRIVE_SYSTEM | TAT_DRIVE_RECOVERY)) &&
        !(users_is_admin() || users_sudo_active()))
        return -2;
    {
        int rc = vfs_format_drive_volume(d->fat_volume);
        u8 zero[512];
        if (rc != 0)
            return rc;
        if (ata_select_device(d->ata_device) != 0)
            return -1;
        kmemset(zero, 0, sizeof(zero));
        if (ata_write_sector(0, zero) != 0)
            return -1;
        ata_flush();
    }
    log_msg("WARN", "%c: wipe removed the disk MBR and boot loader", letter);
    return 0;
}
