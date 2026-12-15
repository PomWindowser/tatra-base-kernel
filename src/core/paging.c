/*
 * paging.c - Identity-map the first 4 GiB with 4 MiB pages.
 *
 * A flat 32-bit kernel needs the framebuffer, the LAPIC page and all of low
 * RAM reachable without a mapping table per task; 1024 page-directory entries
 * with PS set cover exactly that. Every task runs at CPL 0, so the pages are
 * supervisor-only (US=0) rather than user-accessible.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

static u32 page_directory[1024] __attribute__((aligned(4096)));

void paging_init(void)
{
    u32 i;

    for (i = 0; i < 1024; i++)
        page_directory[i] = (i << 22) | 0x83u;  /* present, writable, supervisor, 4 MiB */

    __asm__ volatile("movl %0, %%cr3" : : "r"(page_directory) : "memory");

    u32 cr4;
    __asm__ volatile("movl %%cr4, %0" : "=r"(cr4));
    cr4 |= (1u << 4);  /* PSE: the 4 MiB bit only exists when CR4.PSE is set */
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
        if (page_directory[i] != wanted) {
            page_directory[i] = wanted;
            changed = 1;
        }
    }
    if (changed)
        __asm__ volatile("movl %%cr3, %%eax; movl %%eax, %%cr3" ::: "eax", "memory");
    return 0;
}
