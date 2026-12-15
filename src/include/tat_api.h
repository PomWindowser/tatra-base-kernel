/*
 * tat_api.h - The runtime contract for applications in C:/norm/tools.
 * Applications are flat, position-dependent binaries linked at 0x00080000 and
 * entered by the shell. They never link against the kernel: everything they may
 * touch is reachable through one table copied to the fixed address below. That
 * keeps a tool independent of kernel layout changes and makes the API easy to
 * document and extend without relinking the kernel.
 * 
 * Author: PomWindowser, 2026
 */
#ifndef TAT_API_H
#define TAT_API_H

#define TAT_API_ABI    5u  /* New fields are only ever appended */
#define TAT_API_ADDR   0x00090000u
#define TAT_MAX_ARGS   16
#define TAT_PATH_MAX   128

/* Hidden entries are properties of folders. These flags are shared by the
 * ls and rm tools so the shell and the tools agree on one meaning. */
#define TAT_LS_HIDDEN   0x01u
#define TAT_LS_VISIBLE  0x02u
#define TAT_RM_FORCE    0x01u
#define TAT_RM_ALL      0x02u
#define TAT_RM_HIDDEN   0x04u
#define TAT_RM_VISIBLE  0x08u
#define TAT_LS_MODE_VISIBLE 0u
#define TAT_LS_MODE_HIDDEN  1u
#define TAT_LS_MODE_BOTH    2u

/* Color mode identifiers for set_color_mode() */
#define TAT_COLOR_NORMAL     0u
#define TAT_COLOR_MONOCHROME 1u
#define TAT_COLOR_AMBER      2u
#define TAT_COLOR_GREEN      3u
#define TAT_COLOR_16         4u

struct tat_api {
    unsigned int abi;
    unsigned int size;

    /* Console and shell state. */
    void (*print)(const char *text);
    void (*putchar)(char c);
    void (*clear)(void);
    char *argv[TAT_MAX_ARGS];
    int argc;
    void (*get_cwd)(char *out, unsigned int cap);

    /* Virtual filesystem. Paths may be absolute ("C:/sys") or relative to
     * the invoking shell. Each call returns 0 on success, -1 on error. */
    int (*chdir)(const char *path);
    int (*mkdir)(const char *path, int hidden);
    int (*set_hidden)(const char *path, int hidden);
    int (*remove)(const char *path, unsigned int flags);
    int (*list)(const char *path, unsigned int flags);
    void (*set_ls_mode)(unsigned int mode);
    unsigned int (*get_ls_mode)(void);
    void (*unlock_hidden)(int unlock);
    int (*hidden_unlocked)(void);
    int (*exists)(const char *path);

    /* Instrumentation. */
    unsigned int (*ticks)(void);
    unsigned int (*heap_used)(void);
    unsigned int (*heap_total)(void);
    unsigned int (*mmap_count)(void);
    unsigned int (*memory_kb)(void);
    const char *(*cpu_mode)(void);
    unsigned int (*cpu_count)(void);
    unsigned int (*core_id)(void);
    unsigned int (*current_ring)(void);
    const char *(*current_task)(void);
    void (*print_tasks)(void);

    /* Power and failure paths. */
    void (*shutdown)(void);
    void (*reboot)(void);
    void (*panic)(const char *reason, int recoverable);
    void (*shell_exit)(void);
    int (*stop_task)(const char *name);
    const char *(*version)(void);

    /* Graphics and display, appended in ABI v2. */
    int (*get_screen_info)(unsigned int *width, unsigned int *height,
                           unsigned int *bpp, unsigned int *pitch);
    void (*set_pixel)(unsigned int x, unsigned int y, unsigned int color);
    void (*fill_rect)(unsigned int x, unsigned int y,
                      unsigned int w, unsigned int h, unsigned int color);
    int (*draw_glyph)(unsigned int x, unsigned int y, char c,
                      unsigned int fg, unsigned int bg);
    int (*set_color_mode)(unsigned int mode);
    int (*set_resolution)(unsigned int width, unsigned int height, unsigned int bpp);
    unsigned int (*read_key)(void);

    /* Display geometry additions in ABI v3. */
    unsigned int (*framebuffer_addr)(void);
    int (*video_mode_count)(void);
    int (*video_mode_info)(unsigned int index, unsigned int *width,
                           unsigned int *height, unsigned int *bpp);

    /* Task control additions in ABI v4 and v5. */
    int (*stop_task_force)(const char *name);
    int (*spawn_task)(const char *path, char *name_out, unsigned int name_cap);
};

static inline struct tat_api *tat_api(void)
{
    return (struct tat_api *)TAT_API_ADDR;
}

#endif /* TAT_API_H */