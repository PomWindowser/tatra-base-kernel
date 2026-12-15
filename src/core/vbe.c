/*
 * vbe.c - Ring 0 side of the low-memory VBE INT 0x10 trampoline.
 *
 * The actual BIOS call runs in vbe_tramp.S copied to 0x7000. Requests and
 * results go through a fixed block at 0x7500, and enumerated modes land at
 * 0x2000 so the 16-bit side never has to touch memory above 1 MiB.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

#define VBE_TRAMP_ADDR  0x7000u
#define VBE_TRAMP_MAX   0x400u
#define VBE_BLOCK_ADDR  0x7500u
#define VBE_BLOCK_SIZE  0x40u
#define VBE_INFO_ADDR   0x7800u
#define VBE_MODE_ADDR   0x7A00u
#define VBE_LIST_ADDR   0x2000u
#define VBE_LIST_MAX    64u
#define VBE_ENTRY_SIZE  20u

#define VBE_BLK_STATUS  0x10u
#define VBE_BLK_MODE    0x18u
#define VBE_BLK_WIDTH   0x1Cu
#define VBE_BLK_HEIGHT  0x20u
#define VBE_BLK_BPP     0x24u
#define VBE_BLK_PITCH   0x28u
#define VBE_BLK_PHYS    0x2Cu
#define VBE_BLK_COUNT   0x30u

extern void vbe_tramp_start(void);
extern void vbe_tramp_end(void);

struct vbe_cached_mode {
    u32 mode;
    u32 width;
    u32 height;
    u32 bpp;
    u32 pitch;
};

static struct vbe_cached_mode cached[VBE_LIST_MAX];
static u32 cached_count;

static u32 vbe_call(u32 cmd, u32 width, u32 height, u32 bpp)
{
    volatile u32 *blk = (volatile u32 *)VBE_BLOCK_ADDR;
    const u8 *src = (const u8 *)&vbe_tramp_start;
    u32 size = (u32)((const u8 *)&vbe_tramp_end - src);

    if (size == 0 || size > VBE_TRAMP_MAX)
        return 0xFFFFFFFFu;

    kmemset((void *)VBE_INFO_ADDR, 0, 512);
    kmemset((void *)VBE_MODE_ADDR, 0, 256);
    kmemset((void *)VBE_BLOCK_ADDR, 0, VBE_BLOCK_SIZE);
    kmemcpy((void *)VBE_TRAMP_ADDR, src, size);
    blk[0] = cmd;
    blk[1] = width;
    blk[2] = height;
    blk[3] = bpp;
    __asm__ volatile("" ::: "memory");
    ((void (*)(void))VBE_TRAMP_ADDR)();
    __asm__ volatile("" ::: "memory");
    return *(volatile u32 *)(VBE_BLOCK_ADDR + VBE_BLK_STATUS);
}

void vbe_probe_modes(void)
{
    u32 count;
    u32 i;

    cached_count = 0;
    if (vbe_call(1, 0, 0, 32) != 0)
        return;

    count = *(volatile u32 *)(VBE_BLOCK_ADDR + VBE_BLK_COUNT);
    if (count > VBE_LIST_MAX)
        count = VBE_LIST_MAX;
    for (i = 0; i < count; i++) {
        const volatile u32 *e =
            (const volatile u32 *)(VBE_LIST_ADDR + i * VBE_ENTRY_SIZE);
        u32 mode = e[0];
        u32 width = e[1];
        u32 height = e[2];
        u32 bpp = e[3];
        u32 pitch = e[4];

        if (!width || !height || bpp != 32 || !pitch || pitch < width * 4u)
            continue;
        cached[cached_count].mode = mode;
        cached[cached_count].width = width;
        cached[cached_count].height = height;
        cached[cached_count].bpp = bpp;
        cached[cached_count].pitch = pitch;
        cached_count++;
    }
    log_msg("INFO", "VBE reports %u usable 32bpp modes", cached_count);
}

u32 vbe_mode_count(void)
{
    return cached_count;
}

int vbe_mode_get(u32 index, u32 *mode, u32 *width, u32 *height,
                 u32 *bpp, u32 *pitch)
{
    if (index >= cached_count)
        return -1;
    if (mode)
        *mode = cached[index].mode;
    if (width)
        *width = cached[index].width;
    if (height)
        *height = cached[index].height;
    if (bpp)
        *bpp = cached[index].bpp;
    if (pitch)
        *pitch = cached[index].pitch;
    return 0;
}

int vbe_set_mode(u32 width, u32 height, u32 bpp, struct vbe_mode_result *out)
{
    u32 status;
    u32 pitch;
    u32 phys;
    u64 bytes;

    if (!out)
        return -1;
    kmemset(out, 0, sizeof(*out));
    if (!width || !height || width > 0xFFFFu || height > 0xFFFFu || bpp != 32)
        return -1;

    status = vbe_call(0, width, height, bpp);
    out->status = status;
    if (status != 0)
        return -1;

    out->mode = *(volatile u32 *)(VBE_BLOCK_ADDR + VBE_BLK_MODE);
    out->width = *(volatile u32 *)(VBE_BLOCK_ADDR + VBE_BLK_WIDTH);
    out->height = *(volatile u32 *)(VBE_BLOCK_ADDR + VBE_BLK_HEIGHT);
    out->bpp = *(volatile u32 *)(VBE_BLOCK_ADDR + VBE_BLK_BPP);
    out->pitch = *(volatile u32 *)(VBE_BLOCK_ADDR + VBE_BLK_PITCH);
    out->phys = *(volatile u32 *)(VBE_BLOCK_ADDR + VBE_BLK_PHYS);

    pitch = out->pitch;
    phys = out->phys;
    if (out->width != width || out->height != height || out->bpp != 32 ||
        pitch < width * 4u || phys == 0)
        return -1;
    bytes = (u64)pitch * (u64)height;
    if (bytes > 512ull * 1024u * 1024u)
        return -1;
    if ((u64)phys + bytes > 0x100000000ull)
        return -1;
    if (paging_ensure_identity(phys, (u32)bytes) != 0)
        return -1;
    return 0;
}
