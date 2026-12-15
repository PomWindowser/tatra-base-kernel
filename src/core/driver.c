/*
 * driver.c - Loads the display driver and adapts it to the kernel console.
 *
 * Drivers are flat images loaded at DRIVER_ADDR. A failed or incompatible
 * driver never disables the emergency console; the built-in renderer remains
 * active until a driver passes validation and its init callback succeeds.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"
#include "to_api.h"

static struct driver_info info;
static struct to_driver *drv;
static struct to_api *api;

static void drv_clear(u32 color)
{
    if (drv && drv->clear)
        drv->clear(color);
}

static void drv_fill(int x, int y, int w, int h, u32 color)
{
    if (drv && drv->fill_rect)
        drv->fill_rect(x, y, w, h, color);
}

static void drv_glyph(int x, int y, char c, u32 fg, u32 bg)
{
    if (drv && drv->draw_glyph)
        drv->draw_glyph(x, y, c, fg, bg);
}

static const struct con_ops driver_ops = {
    .clear = drv_clear,
    .fill = drv_fill,
    .glyph = drv_glyph,
};

static int drv_ptr_in_image(const void *ptr, u32 size)
{
    u32 addr = (u32)ptr;
    return addr >= DRIVER_ADDR && addr < DRIVER_ADDR + size;
}

static void driver_log(const char *text)
{
    log_msg("INFO", "%s", text ? text : "");
}

static int driver_register_irq(u32 irq, int (*fn)(void *ctx), void *ctx)
{
    return irq_register(irq, fn, ctx);
}

void driver_load(void)
{
    const struct boot_info *bi = boot_info_get();
    u32 size;
    int read_result;

    kmemset(&info, 0, sizeof(info));
    drv = (struct to_driver *)DRIVER_ADDR;
    api = (struct to_api *)TO_API_ADDR;

    size = vfs_file_size("C:/sys/drivers/tbdg.to");
    if (size == 0 || size >= DRIVER_WINDOW) {
        drv = 0;
        log_msg("WARN", "tbdg.to missing or oversized (%u bytes); using emergency font", size);
        return;
    }

    kmemset((void *)DRIVER_ADDR, 0, DRIVER_WINDOW);
    read_result = vfs_read_file("C:/sys/drivers/tbdg.to",
                                (void *)DRIVER_ADDR, DRIVER_WINDOW);
    if (read_result <= 0) {
        drv = 0;
        log_msg("WARN", "tbdg.to could not be read; using emergency font");
        return;
    }

    kmemset(api, 0, sizeof(*api));
    api->abi = TO_API_ABI;
    api->size = sizeof(*api);
    api->fb = bi ? bi->framebuffer : 0;
    api->pitch = bi ? bi->pitch : 0;
    api->width = bi ? bi->width : 0;
    api->height = bi ? bi->height : 0;
    api->bpp = bi ? bi->bpp : 0;
    api->ticks = timer_ticks();
    api->log = driver_log;
    api->inb = inb;
    api->outb = outb;
    api->inw = inw;
    api->outw = outw;
    api->uptime_ticks = timer_ticks;
    api->register_irq = driver_register_irq;
    api->shutdown = power_shutdown;
    api->reboot = power_reboot;

    if (size < sizeof(struct to_driver)) {
        log_msg("WARN", "tbdg.to is too small for its header; using emergency font");
        drv = 0;
        return;
    }
    if (drv->magic != TO_DRIVER_MAGIC || drv->abi != TO_DRIVER_ABI) {
        log_msg("WARN", "tbdg.to header invalid (magic %x abi %u); using emergency font",
                drv->magic, drv->abi);
        drv = 0;
        return;
    }
    if (!drv_ptr_in_image((const void *)drv->init, size) ||
        !drv_ptr_in_image((const void *)drv->clear, size) ||
        !drv_ptr_in_image((const void *)drv->fill_rect, size) ||
        !drv_ptr_in_image((const void *)drv->draw_glyph, size) ||
        (drv->name && !drv_ptr_in_image(drv->name, size)) ||
        (drv->tick && !drv_ptr_in_image((const void *)drv->tick, size)) ||
        (drv->irq && !drv_ptr_in_image((const void *)drv->irq, size)) ||
        (drv->unload && !drv_ptr_in_image((const void *)drv->unload, size))) {
        log_msg("WARN", "tbdg.to has a bad entry point; using emergency font");
        drv = 0;
        return;
    }
    if (drv->init(api) != 0) {
        log_msg("WARN", "tbdg.to init failed; keeping emergency font");
        drv = 0;
        return;
    }

    info.loaded = 1;
    info.size = size;
    info.name = drv->name;
    info.magic = drv->magic;
    console_use_driver(&driver_ops);
    log_msg("OK", "display driver %s online (%ux%u %u bpp)",
            drv->name ? drv->name : "tbdg",
            api->width, api->height, api->bpp);
}

const struct driver_info *driver_status(void)
{
    return &info;
}

const struct con_ops *driver_console_ops(void)
{
    return info.loaded ? &driver_ops : 0;
}

void driver_tick(u32 ticks)
{
    if (drv && drv->tick)
        drv->tick(ticks);
}

void driver_unload(void)
{
    if (!drv)
        return;
    if (drv->unload)
        drv->unload();
    drv = 0;
    kmemset(&info, 0, sizeof(info));
    console_use_fallback();
    kmemset((void *)DRIVER_ADDR, 0, DRIVER_WINDOW);
    if (api)
        kmemset(api, 0, sizeof(*api));
}

void driver_update_video(u32 fb, u32 pitch, u32 width, u32 height, u32 bpp)
{
    if (!api)
        return;
    api->fb = fb;
    api->pitch = pitch;
    api->width = width;
    api->height = height;
    api->bpp = bpp;
}
