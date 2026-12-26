/*
 * ata.c - Polled PIO access to the primary and secondary ATA channels.
 *
 * Up to four IDE devices are probed and kept in BIOS disk order so the boot
 * volume can follow the drive the BIOS actually booted from. Sector transfers
 * use LBA28 and keep the drive interrupt masked.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

#define ATA_REG_DATA     0
#define ATA_REG_ERROR    1
#define ATA_REG_SECTORS  2
#define ATA_REG_LBA_LO   3
#define ATA_REG_LBA_MID  4
#define ATA_REG_LBA_HI   5
#define ATA_REG_DRIVE    6
#define ATA_REG_STATUS   7
#define ATA_REG_COMMAND  7
#define ATA_REG_CONTROL  0

#define ATA_SR_BSY      0x80
#define ATA_SR_DRDY     0x40
#define ATA_SR_DF       0x20
#define ATA_SR_DRQ      0x08
#define ATA_SR_ERR      0x01

struct ata_channel {
    u16 io;
    u16 control;
};

static const struct ata_channel ata_channels[2] = {
    { 0x1F0, 0x3F6 },
    { 0x170, 0x376 },
};

static struct ata_device_info ata_devs[ATA_MAX_DEVICES];
static int ata_dev_count;
static int ata_cur = -1;

static void ata_delay(const struct ata_channel *ch)
{
    (void)inb(ch->control);
    (void)inb(ch->control);
    (void)inb(ch->control);
    (void)inb(ch->control);
}

static int ata_wait_ready(const struct ata_channel *ch)
{
    u32 spins;

    for (spins = 0; spins < 2000000u; spins++) {
        u8 status = inb((u16)(ch->io + ATA_REG_STATUS));
        if (status == 0xFFu || status == 0x00u)
            return -1;
        if (!(status & ATA_SR_BSY)) {
            if (status & (ATA_SR_ERR | ATA_SR_DF))
                return -1;
            if (status & ATA_SR_DRDY)
                return 0;
        }
    }
    return -1;
}

static int ata_wait_drq(const struct ata_channel *ch)
{
    u32 spins;

    for (spins = 0; spins < 2000000u; spins++) {
        u8 status = inb((u16)(ch->io + ATA_REG_STATUS));
        if (status == 0xFFu || status == 0x00u)
            return -1;
        if (!(status & ATA_SR_BSY)) {
            if (status & (ATA_SR_ERR | ATA_SR_DF))
                return -1;
            if (status & ATA_SR_DRQ)
                return 0;
        }
    }
    return -1;
}

/* IDENTIFY DEVICE returns ERR for ATAPI, but its signature registers are not
 * guaranteed to be ready on the first status read. Wait for the command to
 * finish before deciding whether the position is absent or ATAPI. */
static int ata_wait_command_done(const struct ata_channel *ch, u8 *result)
{
    u32 spins;

    for (spins = 0; spins < 2000000u; spins++) {
        u8 status = inb((u16)(ch->io + ATA_REG_STATUS));
        if (status == 0xFFu || status == 0x00u)
            return -1;
        if (!(status & ATA_SR_BSY)) {
            *result = status;
            return 0;
        }
    }
    return -1;
}

static void ata_insw(u16 port, void *buffer, u32 words)
{
    u16 *p = (u16 *)buffer;
    u32 i;

    __asm__ volatile("cld" ::: "memory");
    for (i = 0; i < words; i++)
        p[i] = inw(port);
}

static void ata_outsw(u16 port, const void *buffer, u32 words)
{
    const u16 *p = (const u16 *)buffer;
    u32 i;

    __asm__ volatile("cld" ::: "memory");
    for (i = 0; i < words; i++)
        outw(port, p[i]);
}

static void ata_parse_model(const u16 id[256], char *out)
{
    int i;
    int len = 40;

    for (i = 0; i < 20; i++) {
        out[i * 2] = (char)(id[27 + i] >> 8);
        out[i * 2 + 1] = (char)(id[27 + i] & 0xFFu);
    }
    out[40] = '\0';
    while (len > 0 && (out[len - 1] == ' ' || out[len - 1] == '\0'))
        out[--len] = '\0';
}

/* READ CAPACITY(10) proves that an ATAPI CD has readable media and supplies
 * its real block count/size. Convert the result to 512-byte units used by the
 * drive table; an empty tray or unreadable medium is not exposed as a volume. */
static int ata_atapi_capacity(const struct ata_channel *ch, u8 select,
                              u32 *sectors)
{
    u16 packet[6] = { 0x0025u, 0, 0, 0, 0, 0 };
    u8 data[8];
    u8 status;
    u32 last_lba;
    u32 block_size;
    u64 total;

    outb(ch->control, 0x02);
    outb((u16)(ch->io + ATA_REG_DRIVE), select);
    ata_delay(ch);
    outb((u16)(ch->io + ATA_REG_ERROR), 0);
    outb((u16)(ch->io + ATA_REG_SECTORS), 0);
    outb((u16)(ch->io + ATA_REG_LBA_LO), 0);
    outb((u16)(ch->io + ATA_REG_LBA_MID), 8);
    outb((u16)(ch->io + ATA_REG_LBA_HI), 0);
    outb((u16)(ch->io + ATA_REG_COMMAND), 0xA0);
    ata_delay(ch);
    if (ata_wait_drq(ch) != 0)
        return -1;
    ata_outsw((u16)(ch->io + ATA_REG_DATA), packet, 6);
    if (ata_wait_drq(ch) != 0)
        return -1;
    ata_insw((u16)(ch->io + ATA_REG_DATA), data, 4);
    if (ata_wait_command_done(ch, &status) != 0 || (status & ATA_SR_ERR))
        return -1;

    last_lba = ((u32)data[0] << 24) | ((u32)data[1] << 16) |
               ((u32)data[2] << 8) | data[3];
    block_size = ((u32)data[4] << 24) | ((u32)data[5] << 16) |
                 ((u32)data[6] << 8) | data[7];
    if (!block_size || (block_size & 511u))
        return -1;
    total = ((u64)last_lba + 1u) * (block_size / 512u);
    if (!total || total > 0xFFFFFFFFull)
        return -1;
    *sectors = (u32)total;
    return 0;
}

static int ata_identify(int channel, int drive, struct ata_device_info *out)
{
    const struct ata_channel *ch = &ata_channels[channel];
    u8 select = drive ? 0xF0u : 0xE0u;
    u8 status;
    u16 id[256];
    u32 sectors;

    outb(ch->control, 0x02);
    outb((u16)(ch->io + ATA_REG_DRIVE), select);
    ata_delay(ch);
    outb((u16)(ch->io + ATA_REG_SECTORS), 0);
    outb((u16)(ch->io + ATA_REG_LBA_LO), 0);
    outb((u16)(ch->io + ATA_REG_LBA_MID), 0);
    outb((u16)(ch->io + ATA_REG_LBA_HI), 0);
    outb((u16)(ch->io + ATA_REG_COMMAND), 0xEC);
    ata_delay(ch);

    /* A nonzero signature alone is not proof of ATAPI presence: absent IDE
     * positions often leave 0xFF in these registers. Accept only the two
     * defined ATAPI signatures, then require IDENTIFY PACKET DEVICE data. */
    if (ata_wait_command_done(ch, &status) != 0)
        return -1;
    {
        u8 sig_lo = inb((u16)(ch->io + ATA_REG_LBA_MID));
        u8 sig_hi = inb((u16)(ch->io + ATA_REG_LBA_HI));
        if ((sig_lo == 0x14u && sig_hi == 0xEBu) ||
            (sig_lo == 0x69u && sig_hi == 0x96u)) {
            outb((u16)(ch->io + ATA_REG_COMMAND), 0xA1);
            ata_delay(ch);
            if (ata_wait_drq(ch) != 0) {
                log_msg("WARN", "ATAPI IDENTIFY PACKET failed at %s %s (status 0x%x)",
                        channel ? "secondary" : "primary",
                        drive ? "slave" : "master",
                        inb((u16)(ch->io + ATA_REG_STATUS)));
                return -1;
            }
            ata_insw((u16)(ch->io + ATA_REG_DATA), id, 256);
            if (((id[0] >> 8) & 0x1Fu) != 5u) {
                log_msg("WARN", "ATAPI identify word 0x%x type %u at %s %s is not CD-ROM",
                        id[0], (id[0] >> 8) & 0x1Fu,
                        channel ? "secondary" : "primary",
                        drive ? "slave" : "master");
                return -1;
            }
            if (ata_atapi_capacity(ch, select, &sectors) != 0) {
                log_msg("INFO", "ATAPI CD at %s %s has no readable media",
                        channel ? "secondary" : "primary",
                        drive ? "slave" : "master");
                return -1;
            }
            kmemset(out, 0, sizeof(*out));
            out->channel = channel;
            out->drive = drive;
            out->kind = ATA_KIND_ATAPI;
            out->sectors = sectors;
            out->state = ATA_STATE_READY;
            ata_parse_model(id, out->model);
            if (!out->model[0])
                kstrncpy(out->model, "ATAPI CD-ROM/DVD", sizeof(out->model));
            return 0;
        }
    }
    if (status & ATA_SR_ERR)
        return -1;
    if (ata_wait_ready(ch) != 0)
        return -1;
    if (ata_wait_drq(ch) != 0)
        return -1;

    ata_insw((u16)(ch->io + ATA_REG_DATA), id, 256);
    sectors = (u32)id[60] | ((u32)id[61] << 16);
    if (id[0] == 0 || id[0] == 0xFFFFu)
        return -1;

    kmemset(out, 0, sizeof(*out));
    out->channel = channel;
    out->drive = drive;
    out->sectors = sectors;
    out->state = sectors && !(id[0] & 0x8000u) ? ATA_STATE_READY :
                                                   ATA_STATE_NO_CAPACITY;
    ata_parse_model(id, out->model);
    if (!out->model[0])
        kstrncpy(out->model, "ATA disk", sizeof(out->model));
    return 0;
}

int ata_scan(void)
{
    int channel;
    int drive;
    u32 bios_disks = 0;

    kmemset(ata_devs, 0, sizeof(ata_devs));
    ata_dev_count = 0;
    ata_cur = -1;
    for (channel = 0; channel < 2; channel++) {
        for (drive = 0; drive < 2; drive++) {
            struct ata_device_info info;
            if (ata_identify(channel, drive, &info) != 0)
                continue;
            if (info.kind == ATA_KIND_ATA)
                info.bios_drive = 0x80u + bios_disks++;
            ata_devs[ata_dev_count++] = info;
            log_msg("INFO", "IDE %s %s %s: %u sectors",
                    channel ? "secondary" : "primary",
                    drive ? "slave" : "master",
                    info.kind == ATA_KIND_ATAPI ? "ATAPI CD-ROM" :
                    info.state == ATA_STATE_READY ? "ATA disk" :
                    "ATA disk (capacity unavailable)", info.sectors);
        }
    }
    return ata_dev_count;
}

int ata_device_count(void)
{
    return ata_dev_count;
}

const struct ata_device_info *ata_device_get(int index)
{
    if (index < 0 || index >= ata_dev_count)
        return 0;
    return &ata_devs[index];
}

int ata_select_device(int index)
{
    if (index < 0 || index >= ata_dev_count)
        return -1;
    ata_cur = index;
    return 0;
}

int ata_select_bios(u32 bios_drive)
{
    int i;

    if (ata_dev_count <= 0)
        return -1;
    for (i = 0; i < ata_dev_count; i++) {
        if (ata_devs[i].bios_drive == bios_drive)
            return ata_select_device(i);
    }
    return ata_select_device(0);
}

int ata_init(void)
{
    const struct boot_info *bi;

    ata_scan();
    if (ata_dev_count <= 0)
        return -1;
    bi = boot_info_get();
    return ata_select_bios(bi ? bi->boot_drive : 0);
}

int ata_ready(void)
{
    return ata_cur >= 0;
}

u32 ata_total_sectors(void)
{
    if (ata_cur < 0)
        return 0;
    return ata_devs[ata_cur].sectors;
}

int ata_read_sector(u32 lba, void *buffer)
{
    const struct ata_device_info *dev;
    const struct ata_channel *ch;
    u8 select;

    if (ata_cur < 0 || !buffer || lba >= ata_devs[ata_cur].sectors)
        return -1;
    dev = &ata_devs[ata_cur];
    ch = &ata_channels[dev->channel];
    select = dev->drive ? 0xF0u : 0xE0u;
    outb(ch->control, 0x02);
    outb((u16)(ch->io + ATA_REG_DRIVE),
         (u8)(select | ((lba >> 24) & 0x0Fu)));
    ata_delay(ch);
    if (ata_devs[ata_cur].state != ATA_STATE_READY || ata_wait_ready(ch) != 0) {
        ata_devs[ata_cur].state = ATA_STATE_INACCESSIBLE;
        return -1;
    }
    outb((u16)(ch->io + ATA_REG_SECTORS), 1);
    outb((u16)(ch->io + ATA_REG_LBA_LO), (u8)(lba & 0xFFu));
    outb((u16)(ch->io + ATA_REG_LBA_MID), (u8)((lba >> 8) & 0xFFu));
    outb((u16)(ch->io + ATA_REG_LBA_HI), (u8)((lba >> 16) & 0xFFu));
    outb((u16)(ch->io + ATA_REG_COMMAND), 0x20);
    if (ata_wait_drq(ch) != 0) {
        ata_devs[ata_cur].state = ATA_STATE_INACCESSIBLE;
        return -1;
    }
    ata_insw((u16)(ch->io + ATA_REG_DATA), buffer, 256);
    return 0;
}

int ata_write_sector(u32 lba, const void *buffer)
{
    const struct ata_device_info *dev;
    const struct ata_channel *ch;
    u8 select;

    if (ata_cur < 0 || !buffer || lba >= ata_devs[ata_cur].sectors)
        return -1;
    dev = &ata_devs[ata_cur];
    ch = &ata_channels[dev->channel];
    select = dev->drive ? 0xF0u : 0xE0u;
    outb(ch->control, 0x02);
    outb((u16)(ch->io + ATA_REG_DRIVE),
         (u8)(select | ((lba >> 24) & 0x0Fu)));
    ata_delay(ch);
    if (ata_wait_ready(ch) != 0)
        return -1;
    outb((u16)(ch->io + ATA_REG_SECTORS), 1);
    outb((u16)(ch->io + ATA_REG_LBA_LO), (u8)(lba & 0xFFu));
    outb((u16)(ch->io + ATA_REG_LBA_MID), (u8)((lba >> 8) & 0xFFu));
    outb((u16)(ch->io + ATA_REG_LBA_HI), (u8)((lba >> 16) & 0xFFu));
    outb((u16)(ch->io + ATA_REG_COMMAND), 0x30);
    if (ata_wait_drq(ch) != 0)
        return -1;
    ata_outsw((u16)(ch->io + ATA_REG_DATA), buffer, 256);
    if (ata_wait_ready(ch) != 0)
        return -1;
    return 0;
}

int ata_flush(void)
{
    const struct ata_device_info *dev;
    const struct ata_channel *ch;
    u8 select;

    if (ata_cur < 0)
        return -1;
    dev = &ata_devs[ata_cur];
    ch = &ata_channels[dev->channel];
    select = dev->drive ? 0xF0u : 0xE0u;
    outb(ch->control, 0x02);
    outb((u16)(ch->io + ATA_REG_DRIVE), select);
    ata_delay(ch);
    if (ata_wait_ready(ch) != 0)
        return -1;
    outb((u16)(ch->io + ATA_REG_COMMAND), 0xE7);
    if (ata_wait_ready(ch) != 0)
        return -1;
    return 0;
}
