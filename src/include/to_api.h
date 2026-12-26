/*
 * to_api.h - Runtime contract for the C:/sys/drivers display driver.
 *
 * The display driver links at 0x00070000 and starts with struct to_driver.
 * The kernel finds the entry points without parsing an ELF. Drivers load while
 * the emergency framebuffer console is still active; a broken driver can
 * therefore fail init and leave a usable screen behind. Audio is not part of
 * the Krivan-Preview; it lives in LATER/ until the Beta/Release Candidate.
 *
 * Author: PomWindowser, 2026
 */

#ifndef TO_API_H
#define TO_API_H

#define TO_API_ABI       3u
#define TO_DRIVER_ABI    1u
#define TO_API_ADDR      0x00091000u
#define TO_DRIVER_ADDR   0x00070000u
#define TO_DRIVER_MAGIC  0x31565244u  /* "DRV1" */
#define TO_DRIVER_WINDOW 0x00010000u

struct to_api {
    unsigned int abi;
    unsigned int size;

    /* Active linear framebuffer. The kernel rewrites these fields after
     * res changes the mode, so drivers must read them on every call. */
    unsigned int fb;
    unsigned int pitch;
    unsigned int width;
    unsigned int height;
    unsigned int bpp;
    unsigned int ticks;

    void (*log)(const char *text);
    unsigned char (*inb)(unsigned short port);
    void (*outb)(unsigned short port, unsigned char value);
    unsigned short (*inw)(unsigned short port);
    void (*outw)(unsigned short port, unsigned short value);
    unsigned int (*uptime_ticks)(void);
    int (*register_irq)(unsigned int irq, int (*fn)(void *ctx), void *ctx);
    void (*shutdown)(void);
    void (*reboot)(void);

    /* Appended in ABI 2: port I/O and temporary display buffers. */
    unsigned int (*inl)(unsigned short port);
    void (*outl)(unsigned short port, unsigned int value);
    void *(*alloc)(unsigned int size);
    void (*free)(void *ptr);
};

struct to_driver {
    unsigned int magic;
    unsigned int abi;
    const char *name;
    int (*init)(struct to_api *api);
    void (*clear)(unsigned int color);
    void (*fill_rect)(int x, int y, int w, int h, unsigned int color);
    void (*draw_glyph)(int x, int y, char c, unsigned int fg, unsigned int bg);
    void (*tick)(unsigned int ticks);
    int (*irq)(unsigned int irq, void *frame);
    void (*unload)(void);
};

static inline struct to_api *to_api(void)
{
    return (struct to_api *)TO_API_ADDR;
}

#endif /* TO_API_H */
