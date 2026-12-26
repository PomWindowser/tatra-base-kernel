/*
 * paging.c - Identity map with user pages for Ring 3 tools.
 *
 * The first 4 MiB use 4 KiB pages because privilege has to change at page
 * granularity: 0x10000..0x9FFFF holds the user heap, stack, tool window and
 * API dispatch page (U/S=1), while low boot data, the VGA/AP trampolines and
 * everything at 1 MiB and above stay supervisor-only. The rest of the address
 * space keeps 4 MiB PSE pages so framebuffer and device MMIO remain reachable.
 *
 * Framebuffer pages are published with paging_allow_user_range() so tools such
 * as playvideo can write pixels directly without a syscall per row.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

static u32 page_directory[1024] __attribute__((aligned(4096)));
static u32 low_pt[1024] __attribute__((aligned(4096)));
static u32 fb_pts[8][1024] __attribute__((aligned(4096)));
static int fb_pt_used[8];

static void reload_cr3(void)
{
    __asm__ volatile("movl %%cr3, %%eax; movl %%eax, %%cr3" ::: "eax", "memory");
}

void paging_init(void)
{
    u32 i;

    for (i = 0; i < 1024; i++) {
        u32 addr = i * 0x1000u;
        u32 flags = 0x03u;  /* present, writable, supervisor */
        if (addr >= TAT_USER_BASE && addr < TAT_USER_LIMIT)
            flags |= 0x04u; /* user accessible */
        low_pt[i] = addr | flags;
    }
    for (i = 0; i < 1024; i++) {
        if (i == 0)
            page_directory[i] = ((u32)low_pt) | 0x07u;
        else
            page_directory[i] = (i << 22) | 0x83u;
    }

    __asm__ volatile("movl %0, %%cr3" : : "r"(page_directory) : "memory");

    u32 cr4;
    __asm__ volatile("movl %%cr4, %0" : "=r"(cr4));
    cr4 |= (1u << 4);
    __asm__ volatile("movl %0, %%cr4" : : "r"(cr4));

    u32 cr0;
    __asm__ volatile("movl %%cr0, %0" : "=r"(cr0));
    cr0 |= 0x80000000u;
    __asm__ volatile("movl %0, %%cr0" : : "r"(cr0) : "memory");
}

int paging_ensure_identity(u32 base, u32 size)
{
    u64 end;
    u32 first;
    u32 last;
    u32 i;
    int changed = 0;

    if (!size)
        return 0;
    end = (u64)base + (u64)size;
    if (end > 0x100000000ull)
        return -1;
    first = base >> 22;
    last = (u32)((end - 1) >> 22);
    for (i = first; i <= last; i++) {
        u32 wanted = (i << 22) | 0x83u;
        if (i == 0)
            continue;  /* managed by the 4 KiB low page table */
        if (page_directory[i] != wanted) {
            page_directory[i] = wanted;
            changed = 1;
        }
    }
    if (changed)
        reload_cr3();
    return 0;
}

/* Publish framebuffer pages as user-writable 4 KiB mappings. The PDE covering
 * the range is replaced by a page table whose entries keep supervisor
 * permissions for every page outside the framebuffer itself. */
/* Publish framebuffer pages as user-writable 4 KiB mappings. Each page-directory
 * entry covering the range is turned into a page table whose entries keep
 * supervisor permissions for every page outside the framebuffer itself, so an
 * alias translated by another directory entry cannot be used to write VRAM. */
int paging_allow_user_range(u32 base, u32 size)
{
    u64 end;
    u32 pde;
    u32 last_pde;
    u32 i;

    if (!size || !base)
        return -1;
    base &= ~0xFFFu;
    end = ((u64)base + size + 0xFFFu) & ~0xFFFull;
    if (end > 0x100000000ull)
        return -1;
    pde = base >> 22;
    last_pde = (u32)((end - 1) >> 22);
    if (last_pde - pde + 1u > 8u)
        return -1;

    for (; pde <= last_pde; pde++) {
        u32 *pt = 0;
        int slot = -1;
        u32 j;
        u32 pbase = pde << 22;

        if (pde == 0) {
            pt = low_pt;
            for (i = 0; i < 1024u; i++) {
                u32 addr = i * 0x1000u;
                if ((u64)addr >= base && (u64)addr < end)
                    low_pt[i] |= 0x04u;
            }
            continue;
        }

        if (page_directory[pde] & 0x80u) {
            for (j = 0; j < 8u; j++) {
                if (fb_pt_used[j] && (page_directory[pde] & ~0xFFFu) == (u32)fb_pts[j]) {
                    slot = (int)j;
                    break;
                }
            }
            if (slot < 0) {
                for (j = 0; j < 8u; j++) {
                    if (!fb_pt_used[j]) {
                        slot = (int)j;
                        break;
                    }
                }
                if (slot < 0)
                    return -1;
                fb_pt_used[slot] = 1;
            }
            pt = fb_pts[slot];
            for (i = 0; i < 1024u; i++) {
                u32 addr = pbase + i * 0x1000u;
                u32 flags = 0x03u;
                if ((u64)addr >= base && (u64)addr < end)
                    flags |= 0x04u;
                pt[i] = addr | flags;
            }
            page_directory[pde] = ((u32)pt) | 0x07u;
        } else {
            pt = (u32 *)(page_directory[pde] & ~0xFFFu);
            if (!pt)
                return -1;
            for (i = 0; i < 1024u; i++) {
                u32 addr = pbase + i * 0x1000u;
                if ((u64)addr >= base && (u64)addr < end)
                    pt[i] |= 0x04u;
            }
        }
    }
    reload_cr3();
    return 0;
}
