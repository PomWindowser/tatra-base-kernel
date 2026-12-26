/*
 * heap.c - Small block allocator for kernel objects.
 *
 * Blocks are 16-byte aligned and carry a 16-byte header. Freed blocks are
 * reused by the next allocation and adjacent free blocks are merged, which
 * matters when hello/bye repeatedly replaces task stacks and image buffers.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

#define HEAP_SIZE (256u * 1024u)
#define HEAP_ALIGN 16u

struct heap_block {
    u32 size;
    u32 used;
    u32 reserved0;
    u32 reserved1;
};

static u8 heap_pool[HEAP_SIZE] __attribute__((aligned(16)));
static u32 heap_high;
static u32 heap_live;

static void heap_coalesce(void)
{
    u8 *cur = heap_pool;
    u8 *end = heap_pool + heap_high;

    while (cur + sizeof(struct heap_block) <= end) {
        struct heap_block *b = (struct heap_block *)cur;
        if (b->size < sizeof(*b) || cur + b->size > end)
            break;
        if (!b->used) {
            while (cur + b->size < end) {
                struct heap_block *next = (struct heap_block *)(cur + b->size);
                if (next->used || next->size < sizeof(*next) ||
                    (u8 *)next + next->size > end)
                    break;
                b->size += next->size;
            }
        }
        cur += b->size;
    }
}

void heap_init(void)
{
    heap_high = 0;
    heap_live = 0;
}

u32 heap_alloc(u32 size, u32 align)
{
    u32 needed;
    u32 total;
    u32 offset;
    u8 *cur;
    u8 *end;

    if (!size)
        size = 1u;
    if (align < 4u)
        align = 4u;
    if (align > HEAP_ALIGN)
        align = HEAP_ALIGN;

    needed = (size + HEAP_ALIGN - 1u) & ~(HEAP_ALIGN - 1u);
    total = sizeof(struct heap_block) + needed;
    if (total < sizeof(struct heap_block) + HEAP_ALIGN)
        total = sizeof(struct heap_block) + HEAP_ALIGN;

    heap_coalesce();
    end = heap_pool + heap_high;
    cur = heap_pool;
    while (cur + sizeof(struct heap_block) <= end) {
        struct heap_block *b = (struct heap_block *)cur;
        if (b->size < sizeof(*b) || cur + b->size > end)
            break;
        if (!b->used && b->size >= total) {
            if (b->size - total >= sizeof(struct heap_block) + HEAP_ALIGN) {
                struct heap_block *tail =
                    (struct heap_block *)(cur + total);
                tail->size = b->size - total;
                tail->used = 0;
                tail->reserved0 = 0;
                tail->reserved1 = 0;
                b->size = total;
            }
            b->used = 1;
            heap_live += b->size;
            kmemset(cur + sizeof(*b), 0, size);
            return (u32)(cur + sizeof(*b));
        }
        cur += b->size;
    }

    if (heap_high + total > HEAP_SIZE)
        return 0;
    cur = heap_pool + heap_high;
    struct heap_block *b = (struct heap_block *)cur;
    b->size = total;
    b->used = 1;
    b->reserved0 = 0;
    b->reserved1 = 0;
    heap_high += total;
    heap_live += total;
    offset = sizeof(struct heap_block);
    kmemset(cur + offset, 0, size);
    return (u32)(cur + offset);
}

void heap_free(void *ptr)
{
    u8 *payload = (u8 *)ptr;
    u8 *hdr;
    struct heap_block *b;

    if (!ptr)
        return;
    if (payload < heap_pool + sizeof(struct heap_block) ||
        payload >= heap_pool + heap_high)
        return;
    if (((u32)payload & (HEAP_ALIGN - 1u)) != 0)
        return;
    hdr = payload - sizeof(struct heap_block);
    b = (struct heap_block *)hdr;
    if (hdr < heap_pool || hdr + sizeof(*b) > heap_pool + heap_high)
        return;
    if (b->size < sizeof(*b) || hdr + b->size > heap_pool + heap_high)
        return;
    if (!b->used)
        return;
    b->used = 0;
    if (heap_live >= b->size)
        heap_live -= b->size;
    else
        heap_live = 0;
}

u32 heap_used(void)
{
    return heap_live;
}

u32 heap_total(void)
{
    return HEAP_SIZE;
}
