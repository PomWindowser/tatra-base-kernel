/*
 * fat32.c - Read/write FAT32 volume on the selected ATA boot disk.
 *
 * The kernel mounts the partition as C:/ and keeps the directory tree in the
 * VFS cache, but directory creation, hidden bits and deletion update the real
 * FAT tables and directory entries so the disk stays the source of truth.
 * Long names are written as VFAT LFN records with a generated 8.3 alias.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

#define FAT32_BPS        512u
#define FAT32_SPC        1u
#define FAT32_RESERVED   128u
#define FAT32_NUM_FATS   2u
#define FAT32_ROOT_CLU   2u
#define FAT32_FSINFO     1u
#define FAT32_BACKUP     6u

#define ATTR_READ_ONLY   0x01u
#define ATTR_HIDDEN      0x02u
#define ATTR_SYSTEM      0x04u
#define ATTR_VOLUME_ID   0x08u
#define ATTR_DIRECTORY   0x10u
#define ATTR_ARCHIVE     0x20u
#define ATTR_LFN         0x0Fu

#define FAT_EOC          0x0FFFFFFFu
#define FAT_BAD          0x0FFFFFF7u
#define FAT_FREE_COUNT_UNKNOWN 0xFFFFFFFFu

struct fat_state {
    int ready;
    int ata_dev;
    u32 part_lba;
    u32 part_sectors;
    u32 total_sectors;
    u32 reserved_sectors;
    u32 num_fats;
    u32 sectors_per_cluster;
    u32 fat_size;
    u32 root_cluster;
    u32 fsinfo_sector;
    u32 backup_boot;
    u32 cluster_count;
    u32 data_lba;
    u32 free_count;
    u32 next_free;
    /* Last sequential cluster walk for ranged reads. Reusing it turns the
     * player's 64 KiB streaming refills into one forward pass over the FAT
     * instead of restarting the chain from cluster 0 for every window. */
    int seq_valid;
    u32 seq_first;
    u32 seq_index;
    u32 seq_cluster;
};

struct found_loc {
    struct fat32_entry entry;
    u32 short_slot;
    u32 group_start;
};

typedef int (*scan_fn)(const struct fat32_entry *entry, u32 short_slot,
                       u32 group_start, void *ctx);

static struct fat_state fat_volumes[FAT32_MAX_VOLUMES];
static struct fat_state *fat = &fat_volumes[0];
static int fat_cur_volume;
static u8 fat_sec[FAT32_BPS];
static u32 fat_sec_lba;
static int fat_sec_valid;
static u8 zero_sec[FAT32_BPS];

static const u8 lfn_pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

static u16 rd16(const u8 *p)
{
    return (u16)(p[0] | ((u16)p[1] << 8));
}

static u32 rd32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
           ((u32)p[3] << 24);
}

static void wr16(u8 *p, u16 value)
{
    p[0] = (u8)(value & 0xFFu);
    p[1] = (u8)((value >> 8) & 0xFFu);
}

static void wr32(u8 *p, u32 value)
{
    p[0] = (u8)(value & 0xFFu);
    p[1] = (u8)((value >> 8) & 0xFFu);
    p[2] = (u8)((value >> 16) & 0xFFu);
    p[3] = (u8)((value >> 24) & 0xFFu);
}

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

static int cluster_ok(u32 cluster)
{
    return cluster >= 2u && cluster < fat->cluster_count + 2u;
}

static u32 cluster_lba(u32 cluster)
{
    return fat->data_lba + (cluster - 2u) * fat->sectors_per_cluster;
}

static u32 cluster_size(void)
{
    return fat->sectors_per_cluster * FAT32_BPS;
}

static int fat_cache_load(u32 sec_offset)
{
    u32 lba;
    if (sec_offset >= fat->fat_size)
        return -1;
    lba = fat->part_lba + fat->reserved_sectors + sec_offset;
    if (fat_sec_valid && fat_sec_lba == lba)
        return 0;
    if (ata_read_sector(lba, fat_sec) != 0) {
        fat_sec_valid = 0;
        return -1;
    }
    fat_sec_lba = lba;
    fat_sec_valid = 1;
    return 0;
}

static int fat_get(u32 cluster, u32 *value)
{
    u32 offset = cluster * 4u;
    u32 sec_offset = offset / FAT32_BPS;
    u32 entry_offset = offset % FAT32_BPS;
    if (!fat->ready || cluster >= fat->cluster_count + 2u)
        return -1;
    if (fat_cache_load(sec_offset) != 0)
        return -1;
    *value = rd32(fat_sec + entry_offset) & 0x0FFFFFFFu;
    return 0;
}

static int fat_set(u32 cluster, u32 value)
{
    u32 offset = cluster * 4u;
    u32 sec_offset = offset / FAT32_BPS;
    u32 entry_offset = offset % FAT32_BPS;
    u32 old;
    u32 copy;
    if (!fat->ready || cluster >= fat->cluster_count + 2u)
        return -1;
    /* Any FAT edit can change a chain behind the ranged-read cache. */
    fat->seq_valid = 0;
    if (fat_cache_load(sec_offset) != 0)
        return -1;
    old = rd32(fat_sec + entry_offset);
    wr32(fat_sec + entry_offset, (old & 0xF0000000u) | (value & 0x0FFFFFFFu));
    fat_sec_lba = fat->part_lba + fat->reserved_sectors + sec_offset;
    fat_sec_valid = 1;
    for (copy = 0; copy < fat->num_fats; copy++) {
        u32 lba = fat->part_lba + fat->reserved_sectors +
                  copy * fat->fat_size + sec_offset;
        if (ata_write_sector(lba, fat_sec) != 0) {
            fat_sec_valid = 0;
            return -1;
        }
    }
    return 0;
}

static int fat_zero_cluster(u32 cluster)
{
    u32 sector;
    for (sector = 0; sector < fat->sectors_per_cluster; sector++) {
        if (ata_write_sector(cluster_lba(cluster) + sector, zero_sec) != 0)
            return -1;
    }
    return 0;
}

static int fat_chain_next(u32 cluster, u32 *next)
{
    u32 value;
    if (fat_get(cluster, &value) != 0)
        return -1;
    if (value >= 0x0FFFFFF8u) {
        *next = 0;
        return 1;
    }
    if (value == FAT_BAD || !cluster_ok(value))
        return -1;
    *next = value;
    return 0;
}

static u32 fat_alloc_cluster(void)
{
    u32 limit = fat->cluster_count + 2u;
    u32 tries;
    u32 cluster;
    if (!fat->ready)
        return 0;
    cluster = fat->next_free;
    if (cluster < 2u || cluster >= limit)
        cluster = 2u;
    for (tries = 0; tries < fat->cluster_count; tries++) {
        u32 value;
        if (fat_get(cluster, &value) != 0)
            return 0;
        if ((value & 0x0FFFFFFFu) == 0) {
            if (fat_set(cluster, FAT_EOC) != 0)
                return 0;
            if (fat_zero_cluster(cluster) != 0) {
                fat_set(cluster, 0);
                return 0;
            }
            fat->next_free = (cluster + 1u < limit) ? cluster + 1u : 2u;
            if (fat->free_count != FAT_FREE_COUNT_UNKNOWN && fat->free_count > 0)
                fat->free_count--;
            return cluster;
        }
        cluster++;
        if (cluster >= limit)
            cluster = 2u;
    }
    return 0;
}

static int fat_free_chain(u32 first)
{
    u32 cluster = first;
    u32 guard = 0;
    if (!cluster_ok(first))
        return first == 0 ? 0 : -1;
    while (cluster_ok(cluster) && guard++ <= fat->cluster_count) {
        u32 next = 0;
        int rc = fat_chain_next(cluster, &next);
        if (rc < 0)
            return -1;
        if (fat_set(cluster, 0) != 0)
            return -1;
        if (fat->free_count != FAT_FREE_COUNT_UNKNOWN &&
            fat->free_count < fat->cluster_count)
            fat->free_count++;
        if (rc == 1)
            break;
        cluster = next;
    }
    return 0;
}

static int fat_write_chain_data(const u8 *data, u32 size, u32 *first_out)
{
    u32 csize = cluster_size();
    u32 needed;
    u32 first = 0;
    u32 prev = 0;
    u32 pos = 0;
    u32 index;
    u8 sec[FAT32_BPS];

    *first_out = 0;
    if (!size)
        return 0;
    needed = (size + csize - 1u) / csize;
    for (index = 0; index < needed; index++) {
        u32 cluster = fat_alloc_cluster();
        u32 sector;
        if (!cluster)
            goto fail;
        if (prev) {
            if (fat_set(prev, cluster) != 0)
                goto fail;
        } else {
            first = cluster;
        }
        prev = cluster;
        for (sector = 0; sector < fat->sectors_per_cluster; sector++) {
            kmemset(sec, 0, sizeof(sec));
            if (pos < size) {
                u32 n = size - pos;
                if (n > FAT32_BPS)
                    n = FAT32_BPS;
                kmemcpy(sec, data + pos, n);
                pos += n;
            }
            if (ata_write_sector(cluster_lba(cluster) + sector, sec) != 0)
                goto fail;
        }
    }
    *first_out = first;
    return 0;
fail:
    if (first)
        fat_free_chain(first);
    return -1;
}

int fat32_read_file_data(u32 first_cluster, u32 size, u8 *out)
{
    u32 cluster = first_cluster;
    u32 remaining = size;
    u32 pos = 0;
    u8 sec[FAT32_BPS];

    if (!fat->ready || !out)
        return -1;
    if (!size)
        return 0;
    if (!cluster_ok(first_cluster))
        return -1;
    while (remaining > 0) {
        u32 sector;
        if (!cluster_ok(cluster))
            return -1;
        for (sector = 0; sector < fat->sectors_per_cluster && remaining > 0;
             sector++) {
            u32 n;
            if (ata_read_sector(cluster_lba(cluster) + sector, sec) != 0)
                return -1;
            n = remaining < FAT32_BPS ? remaining : FAT32_BPS;
            kmemcpy(out + pos, sec, n);
            pos += n;
            remaining -= n;
        }
        if (remaining > 0) {
            u32 next = 0;
            if (fat_chain_next(cluster, &next) != 0)
                return -1;
            cluster = next;
        }
    }
    return (int)pos;
}

int fat32_read_file_data_at(u32 first_cluster, u32 file_size, u32 offset,
                            u32 size, u8 *out)
{
    u32 cluster = first_cluster;
    u32 remaining;
    u32 csize = fat->sectors_per_cluster * FAT32_BPS;
    u32 within;
    u32 pos = 0;
    u8 sec[FAT32_BPS];

    if (!fat->ready || !out || !file_size || offset >= file_size)
        return offset == file_size ? 0 : -1;
    remaining = file_size - offset;
    if (size > remaining)
        size = remaining;
    if (!size)
        return 0;
    /* Only stream the requested range, not the rest of the file. */
    remaining = size;
    if (!cluster_ok(first_cluster))
        return -1;

    within = offset % csize;
    {
        u32 seq_index = offset / csize;
        u32 start_index = seq_index;
        u32 skipped;

        if (fat->seq_valid && fat->seq_first == first_cluster &&
            seq_index >= fat->seq_index) {
            cluster = fat->seq_cluster;
            skipped = seq_index - fat->seq_index;
        } else {
            cluster = first_cluster;
            skipped = seq_index;
        }
        while (skipped > 0) {
            u32 next = 0;
            if (fat_chain_next(cluster, &next) != 0)
                return -1;
            cluster = next;
            if (!cluster_ok(cluster))
                return -1;
            skipped--;
        }
        fat->seq_valid = 1;
        fat->seq_first = first_cluster;
        fat->seq_cluster = cluster;
        fat->seq_index = start_index;
    }

    while (remaining > 0) {
        u32 sector = within / FAT32_BPS;
        u32 sector_end = fat->sectors_per_cluster;
        if (!cluster_ok(cluster))
            return -1;
        for (; sector < sector_end && remaining > 0; sector++) {
            u32 start = within % FAT32_BPS;
            u32 n;
            if (ata_read_sector(cluster_lba(cluster) + sector, sec) != 0)
                return -1;
            n = FAT32_BPS - start;
            if (n > remaining)
                n = remaining;
            kmemcpy(out + pos, sec + start, n);
            pos += n;
            remaining -= n;
            within += n;
        }
        if (remaining > 0) {
            u32 next = 0;
            if (fat_chain_next(cluster, &next) != 0)
                return -1;
            cluster = next;
            within = 0;
            if (fat->seq_valid && fat->seq_first == first_cluster) {
                fat->seq_cluster = cluster;
                fat->seq_index++;
            }
        }
    }
    return (int)pos;
}

static u8 lfn_checksum(const u8 short_name[11])
{
    u8 sum = 0;
    int i;
    for (i = 0; i < 11; i++)
        sum = (u8)(((sum & 1u) << 7) + (sum >> 1) + short_name[i]);
    return sum;
}

static void short_text_name(const u8 short_name[11], u8 ntres, char *out,
                            u32 cap)
{
    char base[9];
    char ext[4];
    int blen = 0;
    int elen = 0;
    int i;
    u32 pos = 0;

    for (i = 7; i >= 0 && short_name[i] == ' '; i--)
        ;
    blen = i + 1;
    for (i = 10; i >= 8 && short_name[i] == ' '; i--)
        ;
    elen = i >= 8 ? i - 7 : 0;
    for (i = 0; i < blen; i++) {
        char c = (char)short_name[i];
        if (ntres & 0x08u) {
            if (c >= 'A' && c <= 'Z')
                c = (char)(c - 'A' + 'a');
        }
        base[i] = c;
    }
    base[blen] = '\0';
    for (i = 0; i < elen; i++) {
        char c = (char)short_name[8 + i];
        if (ntres & 0x10u) {
            if (c >= 'A' && c <= 'Z')
                c = (char)(c - 'A' + 'a');
        }
        ext[i] = c;
    }
    ext[elen] = '\0';

    if (!cap)
        return;
    for (i = 0; i < blen && pos + 1u < cap; i++)
        out[pos++] = base[i];
    if (elen) {
        if (pos + 1u < cap)
            out[pos++] = '.';
        for (i = 0; i < elen && pos + 1u < cap; i++)
            out[pos++] = ext[i];
    }
    out[pos] = '\0';
}

/* FAT directory entries must never expose dot aliases, empty names or drive
 * separators; a stray ":" was showing up as a bogus DIR entry in root lists. */
static int dir_name_is_real(const char *name)
{
    if (!name || !name[0])
        return 0;
    if (kstrcmp(name, ".") == 0 || kstrcmp(name, "..") == 0)
        return 0;
    for (; *name; name++)
        if (*name == ':' || *name == '/' || *name == '\\')
            return 0;
    return 1;
}

static int dir_scan(u32 dir_cluster, scan_fn fn, void *ctx)
{
    u32 cluster = dir_cluster;
    u32 slot = 0;
    u32 seen = 0;
    int lfn_started = 0;
    int lfn_active = 0;
    u8 lfn_checksum_expected = 0;
    u32 lfn_first_slot = 0;
    char lfn[260];

    if (!fat->ready || !cluster_ok(dir_cluster))
        return -1;
    for (;;) {
        u32 base;
        if (!cluster_ok(cluster) || seen++ >= fat->cluster_count)
            return -1;
        base = cluster_lba(cluster);
        u32 si;
        for (si = 0; si < fat->sectors_per_cluster; si++) {
            u8 sec[FAT32_BPS];
            u32 ei;
            if (ata_read_sector(base + si, sec) != 0)
                return -1;
            for (ei = 0; ei < 16; ei++, slot++) {
                const u8 *raw = sec + ei * 32u;
                u8 first = raw[0];
                u8 attr = raw[11];
                struct fat32_entry ent;
                char short_text[16];
                char final_name[64];
                u32 group_start;
                u32 lo;
                u32 hi;
                int rc;
                int use_lfn = 0;

                if (first == 0x00)
                    return 0;
                if (first == 0xE5) {
                    lfn_started = 0;
                    lfn_active = 0;
                    continue;
                }
                if (attr == ATTR_LFN) {
                    if (first & 0x40u) {
                        lfn_started = 1;
                        lfn_active = 1;
                        lfn_first_slot = slot;
                        lfn_checksum_expected = raw[13];
                        kmemset(lfn, 0, sizeof(lfn));
                    } else if (!lfn_started) {
                        continue;
                    }
                    if (!lfn_active || raw[13] != lfn_checksum_expected)
                        lfn_active = 0;
                    if (lfn_active) {
                        u32 seq = first & 0x3Fu;
                        if (seq >= 1u && seq <= 20u) {
                            u32 base_pos = (seq - 1u) * 13u;
                            u32 k;
                            for (k = 0; k < 13u; k++) {
                                u16 code = (u16)(raw[lfn_pos[k]] |
                                                 ((u16)raw[lfn_pos[k] + 1] << 8));
                                u32 dst = base_pos + k;
                                if (dst >= 259u)
                                    continue;
                                if (code == 0 || code == 0xFFFFu)
                                    lfn[dst] = '\0';
                                else if (code < 128u)
                                    lfn[dst] = (char)code;
                                else
                                    lfn[dst] = '?';
                            }
                        }
                    }
                    lfn[259] = '\0';
                    continue;
                }
                if (attr & ATTR_VOLUME_ID) {
                    lfn_started = 0;
                    lfn_active = 0;
                    continue;
                }

                kmemset(&ent, 0, sizeof(ent));
                ent.attr = attr;
                kmemcpy(ent.short_name, raw, 11);
                short_text_name(ent.short_name, raw[12], short_text,
                                sizeof(short_text));
                kmemset(final_name, 0, sizeof(final_name));
                if (lfn_active && lfn_started && lfn[0] &&
                    lfn_checksum_expected == lfn_checksum(ent.short_name)) {
                    u32 len = 0;
                    while (len < 259u && lfn[len])
                        len++;
                    if (len > 0 && len < sizeof(final_name)) {
                        kmemcpy(final_name, lfn, len);
                        final_name[len] = '\0';
                        use_lfn = 1;
                    }
                }
                if (!use_lfn)
                    kstrncpy(final_name, short_text, sizeof(final_name));
                group_start = lfn_started ? lfn_first_slot : slot;
                lfn_started = 0;
                lfn_active = 0;

                if (raw[0] == '.' && (raw[1] == ' ' ||
                    (raw[1] == '.' && raw[2] == ' ')))
                    continue;
                if (!dir_name_is_real(final_name))
                    continue;

                kstrncpy(ent.name, final_name, sizeof(ent.name));
                lo = (u32)raw[26] | ((u32)raw[27] << 8);
                hi = (u32)raw[20] | ((u32)raw[21] << 8);
                ent.first_cluster = (hi << 16) | lo;
                ent.size = rd32(raw + 28);
                ent.crc = (u32)rd16(raw + 14) | ((u32)rd16(raw + 22) << 16);
                rc = fn(&ent, slot, group_start, ctx);
                if (rc != 0)
                    return rc;
            }
        }
        {
            u32 next = 0;
            int rc = fat_chain_next(cluster, &next);
            if (rc < 0)
                return -1;
            if (rc == 1)
                break;
            cluster = next;
        }
    }
    return 0;
}

struct list_ctx {
    fat32_dir_cb cb;
    void *user;
};

static int list_cb(const struct fat32_entry *entry, u32 short_slot,
                   u32 group_start, void *ctx)
{
    struct list_ctx *lc = (struct list_ctx *)ctx;
    (void)short_slot;
    (void)group_start;
    if (!lc->cb)
        return 0;
    return lc->cb(entry, lc->user);
}

int fat32_list_dir(u32 dir_cluster, fat32_dir_cb cb, void *ctx)
{
    struct list_ctx lc;
    int rc;
    lc.cb = cb;
    lc.user = ctx;
    rc = dir_scan(dir_cluster, list_cb, &lc);
    return rc < 0 ? -1 : 0;
}

static int find_cb(const struct fat32_entry *entry, u32 short_slot,
                   u32 group_start, void *ctx)
{
    struct found_loc *found = (struct found_loc *)ctx;
    if (!ci_equal(entry->name, found->entry.name))
        return 0;
    found->entry = *entry;
    found->short_slot = short_slot;
    found->group_start = group_start;
    return 1;
}

static int fat_find_entry(u32 dir_cluster, const char *name,
                          struct found_loc *found)
{
    int rc;
    kmemset(found, 0, sizeof(*found));
    found->entry.name[0] = '\0';
    kstrncpy(found->entry.name, name, sizeof(found->entry.name));
    rc = dir_scan(dir_cluster, find_cb, found);
    if (rc < 0)
        return -1;
    return rc == 1 ? 1 : 0;
}

int fat32_lookup(u32 dir_cluster, const char *name, struct fat32_entry *out)
{
    struct found_loc found;
    int rc;
    if (!name)
        return -1;
    rc = fat_find_entry(dir_cluster, name, &found);
    if (rc == 1 && out)
        *out = found.entry;
    return rc;
}

static int dir_slot_pos(u32 dir_cluster, u32 slot, u32 *lba, u32 *offset)
{
    u32 per_cluster = fat->sectors_per_cluster * 16u;
    u32 cluster_index = slot / per_cluster;
    u32 within = slot % per_cluster;
    u32 cluster = dir_cluster;
    u32 i;

    for (i = 0; i < cluster_index; i++) {
        u32 next = 0;
        if (fat_chain_next(cluster, &next) != 0)
            return -1;
        cluster = next;
    }
    *lba = cluster_lba(cluster) + within / 16u;
    *offset = (within % 16u) * 32u;
    return 0;
}

static int dir_set_slot(u32 dir_cluster, u32 slot, const u8 entry[32])
{
    u32 lba;
    u32 offset;
    u8 sec[FAT32_BPS];
    if (dir_slot_pos(dir_cluster, slot, &lba, &offset) != 0)
        return -1;
    if (ata_read_sector(lba, sec) != 0)
        return -1;
    kmemcpy(sec + offset, entry, 32);
    return ata_write_sector(lba, sec);
}

static int dir_mark_deleted(u32 dir_cluster, u32 slot)
{
    u32 lba;
    u32 offset;
    u8 sec[FAT32_BPS];
    if (dir_slot_pos(dir_cluster, slot, &lba, &offset) != 0)
        return -1;
    if (ata_read_sector(lba, sec) != 0)
        return -1;
    sec[offset] = 0xE5;
    return ata_write_sector(lba, sec);
}

static void dir_write_end_marker(u32 dir_cluster, u32 slot)
{
    u32 lba;
    u32 offset;
    u8 sec[FAT32_BPS];
    if (dir_slot_pos(dir_cluster, slot, &lba, &offset) != 0)
        return;
    if (ata_read_sector(lba, sec) != 0)
        return;
    sec[offset] = 0x00;
    (void)ata_write_sector(lba, sec);
}

static int dir_find_free_slots(u32 dir_cluster, u32 need, u32 *start_out,
                               u32 *end_start_out)
{
    u32 slot = 0;
    u32 run = 0;
    u32 run_start = 0;
    int seen_end = 0;
    u32 end_start = 0xFFFFFFFFu;
    u32 cluster = dir_cluster;
    u32 guard = 0;

    if (!cluster_ok(dir_cluster))
        return -1;
    for (;;) {
        u32 base = cluster_lba(cluster);
        u32 si;
        for (si = 0; si < fat->sectors_per_cluster; si++) {
            u8 sec[FAT32_BPS];
            u32 ei;
            if (ata_read_sector(base + si, sec) != 0)
                return -1;
            for (ei = 0; ei < 16; ei++, slot++) {
                u8 first = sec[ei * 32u];
                int free_slot;
                if (!seen_end && first == 0x00) {
                    seen_end = 1;
                    end_start = slot;
                }
                free_slot = seen_end || first == 0xE5;
                if (free_slot) {
                    if (!run)
                        run_start = slot;
                    run++;
                    if (run >= need) {
                        *start_out = run_start;
                        *end_start_out = end_start;
                        return 0;
                    }
                } else {
                    run = 0;
                }
            }
        }
        {
            u32 next = 0;
            int rc = fat_chain_next(cluster, &next);
            if (rc < 0)
                return -1;
            if (rc == 0) {
                cluster = next;
                if (++guard > fat->cluster_count)
                    return -1;
                continue;
            }
        }
        {
            u32 new_cluster = fat_alloc_cluster();
            if (!new_cluster)
                return -1;
            if (fat_set(cluster, new_cluster) != 0) {
                fat_free_chain(new_cluster);
                return -1;
            }
            cluster = new_cluster;
            if (++guard > fat->cluster_count)
                return -1;
        }
    }
}

static int short_char_ok(char c)
{
    static const char extra[] = "!#$%&'()-@^_`{}~";
    int i;
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
        return 1;
    for (i = 0; extra[i]; i++)
        if (extra[i] == c)
            return 1;
    return 0;
}

static int short_exists_cb(const struct fat32_entry *entry, u32 short_slot,
                           u32 group_start, void *ctx)
{
    const u8 *wanted = (const u8 *)ctx;
    int i;
    (void)short_slot;
    (void)group_start;
    for (i = 0; i < 11; i++)
        if (entry->short_name[i] != wanted[i])
            return 0;
    return 1;
}

static int short_exists(u32 dir_cluster, const u8 short_name[11])
{
    int rc = dir_scan(dir_cluster, short_exists_cb, (void *)short_name);
    if (rc < 0)
        return -1;
    return rc == 1 ? 1 : 0;
}

static int make_short_alias(u32 parent_cluster, const char *name,
                            u8 short_name[11])
{
    char base[64];
    char ext[64];
    int blen = 0;
    int elen = 0;
    int base_src = 0;
    int ext_src = 0;
    int last_dot = -1;
    int i;
    int fits = 1;
    u32 len = kstrlen(name);
    u32 number;

    for (i = 0; i < (int)len; i++) {
        if (name[i] == '.')
            last_dot = i;
    }
    if (last_dot <= 0)
        last_dot = -1;
    if (last_dot > 0) {
        base_src = last_dot;
        ext_src = (int)len - last_dot - 1;
    } else {
        base_src = (int)len;
        ext_src = 0;
    }
    for (i = 0; i < base_src && blen < (int)sizeof(base); i++) {
        char c = name[i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        if (!short_char_ok(c)) {
            c = '_';
            fits = 0;
        }
        base[blen++] = c;
    }
    for (i = 0; i < ext_src && elen < (int)sizeof(ext); i++) {
        char c = name[last_dot + 1 + i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        if (!short_char_ok(c)) {
            c = '_';
            fits = 0;
        }
        ext[elen++] = c;
    }
    if (!blen)
        return -1;
    if (base_src > 8 || ext_src > 3 || base_src != blen || ext_src != elen)
        fits = 0;

    if (fits) {
        u8 candidate[11];
        int exists;
        kmemset(candidate, ' ', 11);
        for (i = 0; i < blen; i++)
            candidate[i] = (u8)base[i];
        for (i = 0; i < elen; i++)
            candidate[8 + i] = (u8)ext[i];
        exists = short_exists(parent_cluster, candidate);
        if (exists < 0)
            return -1;
        if (!exists) {
            kmemcpy(short_name, candidate, 11);
            return 0;
        }
    }

    for (number = 1; number < 1000000u; number++) {
        char suffix[12];
        u32 slen;
        u32 room;
        u8 candidate[11];
        int exists;
        ksnprintf(suffix, sizeof(suffix), "~%u", number);
        slen = kstrlen(suffix);
        room = 8u > slen ? 8u - slen : 1u;
        kmemset(candidate, ' ', 11);
        for (i = 0; i < (int)room && i < blen; i++)
            candidate[i] = (u8)base[i];
        for (i = 0; i < (int)slen && (int)room + i < 8; i++)
            candidate[room + i] = (u8)suffix[i];
        for (i = 0; i < elen && i < 3; i++)
            candidate[8 + i] = (u8)ext[i];
        exists = short_exists(parent_cluster, candidate);
        if (exists < 0)
            return -1;
        if (!exists) {
            kmemcpy(short_name, candidate, 11);
            return 0;
        }
    }
    return -1;
}

static void make_short_entry(u8 entry[32], const u8 short_name[11], u8 attr,
                             u32 first_cluster, u32 size, u32 crc)
{
    kmemset(entry, 0, 32);
    kmemcpy(entry, short_name, 11);
    entry[11] = attr;
    entry[12] = 0;
    wr16(entry + 14, (u16)(crc & 0xFFFFu));
    wr16(entry + 16, 0x0021);
    wr16(entry + 18, 0x0021);
    wr16(entry + 20, (u16)((first_cluster >> 16) & 0xFFFFu));
    wr16(entry + 22, (u16)((crc >> 16) & 0xFFFFu));
    wr16(entry + 24, 0x0021);
    wr16(entry + 26, (u16)(first_cluster & 0xFFFFu));
    wr32(entry + 28, size);
}

static int write_new_entry(u32 parent_cluster, const char *name, u8 attr,
                           u32 first_cluster, u32 size, u32 crc)
{
    u32 len = kstrlen(name);
    u32 lfn_count;
    u32 total;
    u32 start_slot;
    u32 end_start;
    u8 short_name[11];
    u8 checksum;
    u8 entries[21 * 32];
    u32 phys;
    u32 index;

    if (!name || !len || len > 255u)
        return -1;
    lfn_count = (len + 12u) / 13u;
    if (lfn_count < 1u || lfn_count > 20u)
        return -1;
    if (make_short_alias(parent_cluster, name, short_name) != 0)
        return -1;
    total = lfn_count + 1u;
    if (dir_find_free_slots(parent_cluster, total, &start_slot, &end_start) != 0)
        return -1;
    kmemset(entries, 0, sizeof(entries));
    checksum = lfn_checksum(short_name);
    for (phys = 0; phys < lfn_count; phys++) {
        u32 seq = lfn_count - phys;
        u8 *ent = entries + phys * 32u;
        u32 base_pos = (seq - 1u) * 13u;
        u32 k;
        ent[0] = (u8)(seq | (phys == 0 ? 0x40u : 0u));
        ent[11] = ATTR_LFN;
        ent[13] = checksum;
        for (k = 0; k < 13u; k++) {
            u16 code;
            if (base_pos + k < len)
                code = (u16)(u8)name[base_pos + k];
            else if (base_pos + k == len)
                code = 0;
            else
                code = 0xFFFFu;
            ent[lfn_pos[k]] = (u8)(code & 0xFFu);
            ent[lfn_pos[k] + 1] = (u8)((code >> 8) & 0xFFu);
        }
    }
    make_short_entry(entries + lfn_count * 32u, short_name, attr,
                     first_cluster, size, crc);
    for (index = 0; index < total; index++) {
        if (dir_set_slot(parent_cluster, start_slot + index,
                         entries + index * 32u) != 0)
            return -1;
    }
    if (end_start != 0xFFFFFFFFu && start_slot + total > end_start)
        dir_write_end_marker(parent_cluster, start_slot + total);
    return 0;
}

int fat32_mkdir(u32 parent_cluster, const char *name, int hidden,
                u32 *new_cluster)
{
    struct found_loc found;
    u32 cluster;
    u8 sec[FAT32_BPS];
    static const u8 dot[11] = { '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ',
                                ' ', ' ', ' ' };
    static const u8 dotdot[11] = { '.', '.', ' ', ' ', ' ', ' ', ' ', ' ',
                                   ' ', ' ', ' ' };
    u32 up;
    u8 attr;
    int rc;

    if (!fat->ready || !name || !name[0] || kstrlen(name) >= 64u)
        return -1;
    rc = fat_find_entry(parent_cluster, name, &found);
    if (rc != 0)
        return -1;
    cluster = fat_alloc_cluster();
    if (!cluster)
        return -1;
    kmemset(sec, 0, sizeof(sec));
    make_short_entry(sec, dot, ATTR_DIRECTORY, cluster, 0, 0);
    up = parent_cluster == fat->root_cluster ? 0 : parent_cluster;
    make_short_entry(sec + 32, dotdot, ATTR_DIRECTORY, up, 0, 0);
    if (ata_write_sector(cluster_lba(cluster), sec) != 0) {
        fat_free_chain(cluster);
        return -1;
    }
    attr = (u8)(ATTR_DIRECTORY | (hidden ? ATTR_HIDDEN : 0));
    if (write_new_entry(parent_cluster, name, attr, cluster, 0, 0) != 0) {
        fat_free_chain(cluster);
        return -1;
    }
    if (fat32_sync() != 0)
        return -1;
    if (new_cluster)
        *new_cluster = cluster;
    return 0;
}

int fat32_create_file(u32 parent_cluster, const char *name, const u8 *data,
                      u32 size, u32 *new_cluster)
{
    struct found_loc found;
    u32 first = 0;
    int rc;

    if (!fat->ready || !name || !name[0] || kstrlen(name) >= 64u)
        return -1;
    if (!data && size)
        return -1;
    rc = fat_find_entry(parent_cluster, name, &found);
    if (rc != 0)
        return -1;
    if (fat_write_chain_data(data, size, &first) != 0)
        return -1;
    if (write_new_entry(parent_cluster, name, ATTR_ARCHIVE, first, size,
                        kcrc32(data, size)) != 0) {
        if (first)
            fat_free_chain(first);
        return -1;
    }
    if (fat32_sync() != 0)
        return -1;
    if (new_cluster)
        *new_cluster = first;
    return 0;
}

static int delete_child_cb(const struct fat32_entry *entry, u32 short_slot,
                           u32 group_start, void *ctx)
{
    u32 dir_cluster = *(const u32 *)ctx;
    int is_dir = (entry->attr & ATTR_DIRECTORY) ? 1 : 0;
    (void)short_slot;
    (void)group_start;
    return fat32_delete(dir_cluster, entry->name, entry->first_cluster, is_dir);
}

int fat32_delete(u32 parent_cluster, const char *name, u32 first_cluster,
                 int is_dir)
{
    struct found_loc found;
    u32 slot;
    u32 chain;
    int rc;

    if (!fat->ready || !name)
        return -1;
    rc = fat_find_entry(parent_cluster, name, &found);
    if (rc != 1)
        return -1;
    chain = found.entry.first_cluster ? found.entry.first_cluster : first_cluster;
    if (is_dir && cluster_ok(chain)) {
        u32 held = chain;
        rc = dir_scan(chain, delete_child_cb, &held);
        if (rc < 0)
            return -1;
    }
    for (slot = found.group_start; slot <= found.short_slot; slot++) {
        if (dir_mark_deleted(parent_cluster, slot) != 0)
            return -1;
    }
    if (chain && fat_free_chain(chain) != 0)
        return -1;
    if (fat32_sync() != 0)
        return -1;
    return 0;
}

int fat32_set_hidden(u32 parent_cluster, const char *name, int hidden)
{
    struct found_loc found;
    u32 lba;
    u32 offset;
    u8 sec[FAT32_BPS];
    u8 attr;
    int rc;

    if (!fat->ready || !name)
        return -1;
    rc = fat_find_entry(parent_cluster, name, &found);
    if (rc != 1)
        return -1;
    if (dir_slot_pos(parent_cluster, found.short_slot, &lba, &offset) != 0)
        return -1;
    if (ata_read_sector(lba, sec) != 0)
        return -1;
    attr = sec[offset + 11];
    if (hidden)
        attr |= ATTR_HIDDEN;
    else
        attr &= (u8)~ATTR_HIDDEN;
    sec[offset + 11] = attr;
    if (ata_write_sector(lba, sec) != 0)
        return -1;
    return fat32_sync();
}

int fat32_sync(void)
{
    u8 sec[FAT32_BPS];
    u32 free_count;
    u32 next_free;

    if (!fat->ready)
        return -1;
    free_count = fat->free_count;
    if (free_count > fat->cluster_count)
        free_count = FAT_FREE_COUNT_UNKNOWN;
    next_free = fat->next_free;
    if (next_free < 2u || next_free >= fat->cluster_count + 2u)
        next_free = FAT_FREE_COUNT_UNKNOWN;
    kmemset(sec, 0, sizeof(sec));
    wr32(sec + 0, 0x41615252u);
    wr32(sec + 484, 0x61417272u);
    wr32(sec + 488, free_count);
    wr32(sec + 492, next_free);
    wr32(sec + 508, 0xAA550000u);
    if (fat->fsinfo_sector && fat->fsinfo_sector < fat->reserved_sectors) {
        u32 lba = fat->part_lba + fat->fsinfo_sector;
        if (ata_write_sector(lba, sec) != 0)
            return -1;
        if (fat->backup_boot && fat->backup_boot < fat->reserved_sectors &&
            fat->fsinfo_sector + fat->backup_boot < fat->reserved_sectors) {
            if (ata_write_sector(fat->part_lba + fat->backup_boot +
                                 fat->fsinfo_sector, sec) != 0)
                return -1;
        }
    }
    return ata_flush();
}

int fat32_select_volume(int volume)
{
    if (volume < 0 || volume >= FAT32_MAX_VOLUMES)
        return -1;
    if (fat_cur_volume != volume)
        fat_sec_valid = 0;
    fat_cur_volume = volume;
    fat = &fat_volumes[volume];
    if (fat->ready && fat->ata_dev >= 0)
        ata_select_device(fat->ata_dev);
    return 0;
}

static int fat32_format_current(u32 part_lba, u32 part_sectors,
                               const u8 *mbr)
{
    u32 fat_size = 1;
    u32 clusters = 0;
    int ata_dev = fat->ata_dev;
    u8 boot[FAT32_BPS];
    u8 sec[FAT32_BPS];

    if (part_sectors <= FAT32_RESERVED + FAT32_NUM_FATS + 1u)
        return -1;
    for (;;) {
        u32 used;
        u32 need;
        if (fat_size > part_sectors)
            return -1;
        used = FAT32_RESERVED + FAT32_NUM_FATS * fat_size;
        if (used >= part_sectors)
            return -1;
        clusters = (part_sectors - used) / FAT32_SPC;
        need = (u32)(((u64)(clusters + 2u) * 4u + FAT32_BPS - 1u) / FAT32_BPS);
        if (need <= fat_size && (u64)(clusters + 2u) * 4u <= (u64)fat_size * FAT32_BPS)
            break;
        fat_size = need > fat_size ? need : fat_size + 1u;
    }
    if (clusters < 65525u) {
        log_msg("ERROR", "disk has only %u clusters, too small for FAT32", clusters);
        return -1;
    }

    kmemset(fat, 0, sizeof(*fat));
    fat->ready = 1;
    fat->ata_dev = ata_dev;
    fat->part_lba = part_lba;
    fat->part_sectors = part_sectors;
    fat->total_sectors = part_sectors;
    fat->reserved_sectors = FAT32_RESERVED;
    fat->num_fats = FAT32_NUM_FATS;
    fat->sectors_per_cluster = FAT32_SPC;
    fat->fat_size = fat_size;
    fat->root_cluster = FAT32_ROOT_CLU;
    fat->fsinfo_sector = FAT32_FSINFO;
    fat->backup_boot = FAT32_BACKUP;
    fat->cluster_count = clusters;
    fat->data_lba = part_lba + FAT32_RESERVED + FAT32_NUM_FATS * fat_size;
    fat->free_count = clusters;
    fat->next_free = 2;
    fat_sec_valid = 0;

    kmemset(sec, 0, sizeof(sec));
    {
        u32 sector;
        for (sector = 0; sector < FAT32_RESERVED; sector++) {
            if (ata_write_sector(part_lba + sector, sec) != 0)
                return -1;
        }
        for (u32 copy = 0; copy < FAT32_NUM_FATS; copy++) {
            for (sector = 0; sector < fat_size; sector++) {
                if (ata_write_sector(part_lba + FAT32_RESERVED +
                                     copy * fat_size + sector, sec) != 0)
                    return -1;
            }
        }
    }

    kmemset(boot, 0, sizeof(boot));
    boot[0] = 0xEB;
    boot[1] = 0x58;
    boot[2] = 0x90;
    kmemcpy(boot + 3, "TATRA   ", 8);
    wr16(boot + 11, FAT32_BPS);
    boot[13] = (u8)FAT32_SPC;
    wr16(boot + 14, FAT32_RESERVED);
    boot[16] = (u8)FAT32_NUM_FATS;
    wr16(boot + 17, 0);
    wr16(boot + 19, 0);
    boot[21] = 0xF8;
    wr16(boot + 22, 0);
    wr16(boot + 24, 63);
    wr16(boot + 26, 16);
    wr32(boot + 28, part_lba);
    wr32(boot + 32, part_sectors);
    wr32(boot + 36, fat_size);
    wr16(boot + 40, 0);
    wr16(boot + 42, 0);
    wr32(boot + 44, FAT32_ROOT_CLU);
    wr16(boot + 48, FAT32_FSINFO);
    wr16(boot + 50, FAT32_BACKUP);
    boot[64] = 0x80;
    boot[66] = 0x29;
    wr32(boot + 67, 0x54415452u);
    kmemcpy(boot + 71, "TATRA FAT32", 11);
    kmemcpy(boot + 82, "FAT32   ", 8);
    boot[90] = 0xFA;
    boot[91] = 0xF4;
    boot[92] = 0xEB;
    boot[93] = 0xFC;
    /* The volume boot sector and its backup copy must stay valid FAT32 BPBs.
     * The MBR/stage-1 code is written separately at LBA 0 by the installer. */
    (void)mbr;
    boot[510] = 0x55;
    boot[511] = 0xAA;
    if (ata_write_sector(part_lba, boot) != 0)
        return -1;
    if (ata_write_sector(part_lba + FAT32_BACKUP, boot) != 0)
        return -1;

    if (fat_set(0, 0x0FFFFFF8u) != 0)
        return -1;
    if (fat_set(1, 0x0FFFFFFFu) != 0)
        return -1;
    if (fat_set(FAT32_ROOT_CLU, FAT_EOC) != 0)
        return -1;
    if (fat_zero_cluster(FAT32_ROOT_CLU) != 0)
        return -1;
    fat->free_count = clusters - 1u;
    fat->next_free = 3;
    return fat32_sync();
}

int fat32_format_volume(int volume, int ata_device, u32 part_lba,
                        u32 part_sectors, const u8 *mbr)
{
    if (volume < 0 || volume >= FAT32_MAX_VOLUMES)
        return -1;
    if (ata_select_device(ata_device) != 0)
        return -1;
    fat_cur_volume = volume;
    fat = &fat_volumes[volume];
    fat_sec_valid = 0;
    kmemset(fat, 0, sizeof(*fat));
    fat->ata_dev = ata_device;
    return fat32_format_current(part_lba, part_sectors, mbr);
}

int fat32_format(u32 part_lba, u32 part_sectors, const u8 *mbr)
{
    int vol = fat_cur_volume;
    int dev = fat->ata_dev;
    return fat32_format_volume(vol, dev, part_lba, part_sectors, mbr);
}

int fat32_mount_volume(int volume, int ata_device, u32 part_lba,
                       u32 part_sectors)
{
    u8 bpb[FAT32_BPS];
    u8 info[FAT32_BPS];
    u32 total_sectors;
    u32 fat_size;
    u32 cluster_count;
    u32 root_cluster;
    u32 reserved;
    u32 num_fats;
    u32 used;
    u32 spc;

    if (volume < 0 || volume >= FAT32_MAX_VOLUMES || !part_lba || !part_sectors)
        return -1;
    if (ata_select_device(ata_device) != 0)
        return -1;
    fat_cur_volume = volume;
    fat = &fat_volumes[volume];
    fat_sec_valid = 0;
    kmemset(fat, 0, sizeof(*fat));
    fat->ata_dev = ata_device;

    if (ata_read_sector(part_lba, bpb) != 0) {
        log_msg("ERROR", "cannot read FAT32 boot sector at LBA %u", part_lba);
        return -1;
    }
    if (bpb[510] != 0x55 || bpb[511] != 0xAA ||
        rd16(bpb + 11) != FAT32_BPS || rd16(bpb + 17) != 0 ||
        rd16(bpb + 22) != 0) {
        log_msg("ERROR", "partition at LBA %u is not FAT32", part_lba);
        return -1;
    }
    total_sectors = rd32(bpb + 32);
    fat_size = rd32(bpb + 36);
    root_cluster = rd32(bpb + 44);
    reserved = rd16(bpb + 14);
    num_fats = bpb[16];
    spc = bpb[13];
    if (!total_sectors || total_sectors > part_sectors || !fat_size ||
        spc == 0 || reserved == 0 || num_fats == 0 || root_cluster < 2u)
        return -1;
    used = reserved + num_fats * fat_size;
    if (used >= total_sectors)
        return -1;
    cluster_count = (total_sectors - used) / spc;
    if (!cluster_count || root_cluster >= cluster_count + 2u)
        return -1;

    fat->ready = 1;
    fat->part_lba = part_lba;
    fat->part_sectors = part_sectors;
    fat->total_sectors = total_sectors;
    fat->reserved_sectors = reserved;
    fat->num_fats = num_fats;
    fat->sectors_per_cluster = spc;
    fat->fat_size = fat_size;
    fat->root_cluster = root_cluster;
    fat->fsinfo_sector = rd16(bpb + 48);
    fat->backup_boot = rd16(bpb + 50);
    fat->cluster_count = cluster_count;
    fat->data_lba = part_lba + reserved + num_fats * fat_size;
    fat->free_count = FAT_FREE_COUNT_UNKNOWN;
    fat->next_free = 2;

    if (fat->fsinfo_sector && fat->fsinfo_sector < fat->reserved_sectors &&
        ata_read_sector(fat->part_lba + fat->fsinfo_sector, info) == 0 &&
        rd32(info + 0) == 0x41615252u && rd32(info + 484) == 0x61417272u &&
        rd32(info + 508) == 0xAA550000u) {
        u32 fc = rd32(info + 488);
        u32 nf = rd32(info + 492);
        if (fc <= fat->cluster_count)
            fat->free_count = fc;
        if (nf >= 2u && nf < fat->cluster_count + 2u)
            fat->next_free = nf;
    }
    log_msg("OK", "FAT32 volume %d at LBA %u: %u clusters, %u sectors/cluster",
            volume, fat->part_lba, fat->cluster_count, fat->sectors_per_cluster);
    return 0;
}

int fat32_mount(void)
{
    /* Volumes are mounted per drive by the VFS through the drive table, so this
     * convenience entry only re-reads the first volume's boot sector. */
    return fat32_mount_volume(0, fat ? fat->ata_dev : 0,
                              fat ? fat->part_lba : 0,
                              fat ? fat->part_sectors : 0);
}
u32 fat32_root_cluster(void)
{
    return fat->root_cluster;
}

u32 fat32_cluster_count(void)
{
    return fat->cluster_count;
}

u32 fat32_partition_lba(void)
{
    return fat->part_lba;
}

u32 fat32_partition_sectors(void)
{
    return fat->part_sectors;
}

/* Address of a mounted volume slot; the installer needs it before the drive
 * table exists. */
int fat32_volume_lba(int volume, u32 *lba, u32 *sectors)
{
    if (volume < 0 || volume >= FAT32_MAX_VOLUMES)
        return -1;
    if (!fat_volumes[volume].ready)
        return -1;
    if (lba)
        *lba = fat_volumes[volume].part_lba;
    if (sectors)
        *sectors = fat_volumes[volume].part_sectors;
    return 0;
}
