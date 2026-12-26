/*
 * driver.c - Display driver loading.
 *
 * The only loadable driver in the Krivan-Preview is tbdg.to, the text and
 * rectangle display service. A missing or rejected driver leaves the emergency
 * console active so the kernel still has a usable screen. Audio is not part of
 * this preview; the sound work lives in LATER/ until Beta.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"
#include "to_api.h"
#include "api_module.h"

static struct driver_info info;
static struct to_driver *drv;
static struct to_api *api;

#define TO_API_MODULE_MAX  512u

static u8 to_module_image[TO_API_MODULE_MAX];
typedef void (*generic_fn)(void);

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

static int ptr_in_window(const void *ptr, u32 base, u32 size)
{
    u32 addr = (u32)ptr;
    return addr >= base && addr < base + size;
}

static void driver_log(const char *text)
{
    log_msg("INFO", "%s", text ? text : "");
}

static void *driver_alloc(u32 size)
{
    return (void *)heap_alloc(size, 16);
}

static void driver_free(void *ptr)
{
    heap_free(ptr);
}

static int driver_register_irq(u32 irq, int (*fn)(void *ctx), void *ctx)
{
    return irq_register(irq, fn, ctx);
}

static u32 fn_word(generic_fn fn)
{
    union {
        generic_fn fn;
        u32 word;
    } u;
    u.fn = fn;
    return u.word;
}

static u32 service_word(u32 id)
{
    switch (id) {
    case 1: return fn_word((generic_fn)driver_log);
    case 2: return fn_word((generic_fn)inb);
    case 3: return fn_word((generic_fn)outb);
    case 4: return fn_word((generic_fn)inw);
    case 5: return fn_word((generic_fn)outw);
    case 6: return fn_word((generic_fn)timer_ticks);
    case 7: return fn_word((generic_fn)driver_register_irq);
    case 8: return fn_word((generic_fn)power_shutdown);
    case 9: return fn_word((generic_fn)power_reboot);
    case 10: return fn_word((generic_fn)inl);
    case 11: return fn_word((generic_fn)outl);
    case 12: return fn_word((generic_fn)driver_alloc);
    case 13: return fn_word((generic_fn)driver_free);
    default: return 0;
    }
}

static int to_api_module_load_validate(void)
{
    const struct to_api_module *mod =
        (const struct to_api_module *)to_module_image;
    const struct to_api_module_header *h;
    const char *path = boot_config_to_api_path();
    u32 size;
    u32 i;
    int got;

    if (!path || !path[0])
        return -1;
    size = vfs_file_size(path);
    if (size < sizeof(struct to_api_module) || size > sizeof(to_module_image))
        return -1;
    kmemset(to_module_image, 0, sizeof(to_module_image));
    got = vfs_read_file(path, to_module_image, size);
    if (got != (int)size)
        return -1;
    h = &mod->header;
    if (h->magic != TO_API_MODULE_MAGIC ||
        h->version != API_MODULE_VERSION ||
        h->abi != TO_API_ABI ||
        h->table_size != (unsigned int)sizeof(struct to_api) ||
        h->word_count != (unsigned int)(sizeof(struct to_api) / 4u) ||
        h->driver_abi != TO_DRIVER_ABI ||
        h->header_size != (unsigned int)sizeof(*h) ||
        h->reserved != 0u)
        return -1;
    for (i = 0; i < TO_API_MODULE_WORDS; i++) {
        u32 id = mod->services[i];
        if (i < 8u) {
            if (id != 0u)
                return -1;
        } else if (id < 1u || id > 13u) {
            return -1;
        }
    }
    return 0;
}

static void driver_setup_api(void)
{
    const struct boot_info *bi = boot_info_get();
    const struct to_api_module *mod =
        (const struct to_api_module *)to_module_image;
    u32 *words = (u32 *)api;
    u32 i;

    kmemset(api, 0, sizeof(*api));
    for (i = 0; i < TO_API_MODULE_WORDS; i++)
        words[i] = service_word(mod->services[i]);
    api->abi = TO_API_ABI;
    api->size = sizeof(*api);
    api->fb = bi ? bi->framebuffer : 0;
    api->pitch = bi ? bi->pitch : 0;
    api->width = bi ? bi->width : 0;
    api->height = bi ? bi->height : 0;
    api->bpp = bi ? bi->bpp : 0;
    api->ticks = timer_ticks();
}

static void display_load(void)
{
    const char *path = boot_config_display_path();
    u32 size = vfs_file_size(path);
    int read_result;

    if (size == 0 || size >= DRIVER_WINDOW) {
        drv = 0;
        log_msg("WARN", "%s missing or oversized (%u bytes); using emergency font",
                path, size);
        return;
    }

    kmemset((void *)DRIVER_ADDR, 0, DRIVER_WINDOW);
    read_result = vfs_read_file(path, (void *)DRIVER_ADDR, DRIVER_WINDOW);
    if (read_result <= 0) {
        drv = 0;
        log_msg("WARN", "tbdg.to could not be read; using emergency font");
        return;
    }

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
    if (!ptr_in_window((const void *)drv->init, DRIVER_ADDR, size) ||
        !ptr_in_window((const void *)drv->clear, DRIVER_ADDR, size) ||
        !ptr_in_window((const void *)drv->fill_rect, DRIVER_ADDR, size) ||
        !ptr_in_window((const void *)drv->draw_glyph, DRIVER_ADDR, size) ||
        (drv->name && !ptr_in_window(drv->name, DRIVER_ADDR, size)) ||
        (drv->tick && !ptr_in_window((const void *)drv->tick, DRIVER_ADDR, size)) ||
        (drv->irq && !ptr_in_window((const void *)drv->irq, DRIVER_ADDR, size)) ||
        (drv->unload && !ptr_in_window((const void *)drv->unload, DRIVER_ADDR, size))) {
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

void driver_load(void)
{
    kmemset(&info, 0, sizeof(info));
    drv = 0;
    api = 0;
    kmemset((void *)TO_API_ADDR, 0, sizeof(struct to_api));
    kmemset((void *)DRIVER_ADDR, 0, DRIVER_WINDOW);
    if (to_api_module_load_validate() != 0) {
        log_msg("ERROR", "to_api.tat missing or invalid: .to drivers disabled");
        console_printf("TO API: missing or invalid %s; .to drivers disabled\n",
                       boot_config_to_api_path()[0] ? boot_config_to_api_path()
                                                    : "to_api.tat");
        return;
    }
    drv = (struct to_driver *)DRIVER_ADDR;
    api = (struct to_api *)TO_API_ADDR;
    driver_setup_api();
    display_load();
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
