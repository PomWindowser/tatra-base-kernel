/*
 * playvideo.tat - RIFF AVI player for the framebuffer.
 * Usage: playvideo <path>
 *
 * Video frames are 00dc/00db chunks encoded as BI_RGB, BI_RLE8 or baseline
 * MJPEG. Audio streams are ignored; playback is video-only.
 *
 * Frames are paced from the AVI header interval against the millisecond
 * uptime clock.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

#ifndef HOST_TEST
void *memset(void *dst, int value, unsigned int n);
void *memcpy(void *dst, const void *src, unsigned int n);
void *memmove(void *dst, const void *src, unsigned int n);
#endif

#define KEY_ESC 0x1Bu
#define KEY_Q 'q'

#define BI_RGB    0u
#define BI_RLE8   1u
#define CODEC_RGB 0u
#define CODEC_RLE 1u
#define CODEC_JPG 2u

#define VIDEO_CHUNK_LIMIT (128u * 1024u)

typedef unsigned char u8;
typedef unsigned short u16;
typedef signed char s8;
typedef signed short s16;
typedef unsigned int u32;
typedef signed int s32;

struct video_fmt {
    s32 width;
    s32 height;
    u32 bits;
    u32 codec;
    u32 clr_used;
    u8 *palette;
};

struct avi_info {
    u32 movi_start;
    u32 movi_end;
    u32 frame_us;
    s32 avih_width;
    s32 avih_height;
    int has_video;
    struct video_fmt video;
};

struct jpeg_huff {
    u8 counts[17];
    u16 mincode[17];
    u16 maxcode[17];
    u16 valptr[17];
    u8 values[256];
};

struct jpeg {
    const u8 *data;
    u32 size;
    u32 pos;
    u32 bits;
    int bit_count;
    int marker;
    int error;

    int width;
    int height;
    int mcu_w;
    int mcu_h;
    int ncomp;
    int hmax;
    int vmax;
    int restart_interval;
    int restart_left;
    int mcu_col;
    int mcu_row;

    struct {
        int id;
        int h;
        int v;
        int tq;
        int dc;
        int ac;
        int pred;
    } comp[3];

    u16 qt[4][64];
    struct jpeg_huff dc[4];
    struct jpeg_huff ac[4];
    u8 blocks[3][4][64];
};

static struct tat_api *api;
static u32 screen_w;
static u32 screen_h;
static int video_x0;
static int video_y0;
static int draw_scale = 1;
static u32 fps_frames;
static u32 fps_last;
static u32 fps_window_start;
static u32 fps_value;
static int fps_have_last;

/* Streamed AVI reads go through a read-ahead window so chunk headers and
 * payloads are copied from memory. Sequential refills also keep the kernel's
 * FAT-chain read cursor moving forward instead of restarting at cluster zero. */
#define STREAM_CACHE (64u * 1024u)
static u8 *stream_buf;
static u32 stream_off;
static u32 stream_len;
static u32 clip_size;
static const char *clip_path;

/* Frame payloads are read into one reusable buffer sized for the largest
 * chunk of the clip. */
static u8 *frame_buf;
static u32 frame_cap;

static void error_add(const char *text);
static void error_u32(u32 value);

/* Cacheless fallback used only when the 64 KiB window could not be allocated. */
static int direct_read(u32 offset, u8 *dst, u32 len)
{
    while (len) {
        int got = api->read_at(clip_path, offset, dst, len);
        if (got < 0) {
            error_add("file read error at offset ");
            error_u32(offset);
            error_add(" (wanted ");
            error_u32(len);
            error_add(" bytes)");
            return -1;
        }
        if (got == 0) {
            error_add("unexpected end of file at offset ");
            error_u32(offset);
            error_add(" (wanted ");
            error_u32(len);
            error_add(" bytes)");
            return -1;
        }
        offset += (u32)got;
        dst += got;
        len -= (u32)got;
    }
    return 0;
}

/* Video pixels are written straight into the linear framebuffer instead of
 * calling fill_rect per pixel (which re-clips and re-checks the colour mode on
 * every call). */
static u8 *fb_base;
static u32 fb_pitch;
static u32 fb_bytes;
static int clip_x0;
static int clip_y0;
static int clip_x1;
static int clip_y1;

/* Keeping the decoder state in BSS avoids allocating and zeroing ~4.5 KiB on
 * the heap for every frame. */
static struct jpeg jpeg_state;

/* Diagnostics are buffered and printed after stop_clip() clears the screen,
 * so the failure reason is still visible at the shell prompt. */
#define ERROR_CAP 192
static char error_text[ERROR_CAP];
static u32 error_len;

static void error_clear(void)
{
    error_len = 0;
    error_text[0] = '\0';
}

static void error_ch(char c)
{
    if (error_len + 1u < ERROR_CAP) {
        error_text[error_len++] = c;
        error_text[error_len] = '\0';
    }
}

static void error_add(const char *text)
{
    if (!text)
        return;
    while (*text)
        error_ch(*text++);
}

static void error_u32(u32 value)
{
    char digits[12];
    int n = 0;

    if (!value) {
        error_ch('0');
        return;
    }
    while (value && n < 10) {
        digits[n++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    while (n)
        error_ch(digits[--n]);
}

static void error_s32(s32 value)
{
    if (value < 0) {
        error_ch('-');
        error_u32((u32)(-value));
    } else {
        error_u32((u32)value);
    }
}

static void error_hex32(u32 value)
{
    static const char hex[] = "0123456789abcdef";

    error_add("0x");
    for (int shift = 28; shift >= 0; shift -= 4)
        error_ch(hex[(value >> (u32)shift) & 15u]);
}

static void error_emit(void)
{
    api->print("playvideo: ");
    api->print(error_text[0] ? error_text : "playback failed");
    api->putchar('\n');
}

static u32 le32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
           ((u32)p[3] << 24);
}

static u16 le16(const u8 *p)
{
    return (u16)(p[0] | ((u16)p[1] << 8));
}

static u16 be16(const u8 *p)
{
    return (u16)(((u16)p[0] << 8) | p[1]);
}

static u32 clamp_color(s32 value)
{
    if (value < 0)
        return 0u;
    if (value > 255)
        return 255u;
    return (u32)value;
}

static void draw_rect(int x, int y, int w, int h, u32 color)
{
    int sw = (int)screen_w;
    int sh = (int)screen_h;

    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (w <= 0 || h <= 0 || x >= sw || y >= sh)
        return;
    if (x + w > sw)
        w = sw - x;
    if (y + h > sh)
        h = sh - y;
    if (!fb_base) {
        api->fill_rect((unsigned int)x, (unsigned int)y,
                       (unsigned int)w, (unsigned int)h, color);
        return;
    }
    if (fb_bytes == 4) {
        u32 step = fb_pitch >> 2;
        u32 *row = (u32 *)(fb_base + (u32)y * fb_pitch) + (u32)x;
        for (int yy = 0; yy < h; yy++) {
            u32 *p = row;
            for (int xx = 0; xx < w; xx++)
                *p++ = color;
            row += step;
        }
    } else if (fb_bytes == 3) {
        for (int yy = 0; yy < h; yy++) {
            u8 *p = fb_base + (u32)(y + yy) * fb_pitch + (u32)x * 3u;
            for (int xx = 0; xx < w; xx++) {
                p[0] = (u8)color;
                p[1] = (u8)(color >> 8);
                p[2] = (u8)(color >> 16);
                p += 3;
            }
        }
    }
}

/* 6x7 bitmap rows for the HUD counter glyphs '0'-'9' and ':', indexed by the
 * character minus '0'. Rows are drawn at font scale 2. Bit 5 is the leftmost
 * pixel. */
static const u8 hud_digits[11][7] = {
    { 0x1E, 0x33, 0x37, 0x3F, 0x3B, 0x33, 0x1E }, /* 0 */
    { 0x0C, 0x1C, 0x0C, 0x0C, 0x0C, 0x0C, 0x3F }, /* 1 */
    { 0x1E, 0x33, 0x03, 0x0E, 0x18, 0x30, 0x3F }, /* 2 */
    { 0x1E, 0x33, 0x03, 0x0E, 0x03, 0x33, 0x1E }, /* 3 */
    { 0x06, 0x0E, 0x16, 0x26, 0x3F, 0x06, 0x06 }, /* 4 */
    { 0x3F, 0x30, 0x3E, 0x03, 0x03, 0x33, 0x1E }, /* 5 */
    { 0x0E, 0x18, 0x30, 0x3E, 0x33, 0x33, 0x1E }, /* 6 */
    { 0x3F, 0x03, 0x06, 0x0C, 0x18, 0x18, 0x18 }, /* 7 */
    { 0x1E, 0x33, 0x33, 0x1E, 0x33, 0x33, 0x1E }, /* 8 */
    { 0x1E, 0x33, 0x33, 0x1F, 0x03, 0x06, 0x3C }, /* 9 */
    { 0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00 }, /* : */
};

#define HUD_CW 14 /* 6 columns of 2px plus 2px of spacing */
#define HUD_FPS_X   56
#define HUD_FRAME_X 200

static void draw_pattern(int x, int y, const u8 *rows, u32 fg)
{
    for (int row = 0; row < 7; row++) {
        u8 bits = rows[row];
        for (int col = 0; col < 6; col++) {
            if (bits & (0x20u >> col))
                draw_rect(x + col * 2, y + row * 2, 2, 2, fg);
        }
    }
}

/* Write one source pixel (scaled). Frames are drawn whole, so there is no
 * pixel cache any more: the memory is better spent on the stream window. */
static void draw_pixel(int x, int y, u32 color)
{
    int dx;
    int dy;
    u8 *p;

    dx = video_x0 + x * draw_scale;
    dy = video_y0 + y * draw_scale;
    if (dx < clip_x0 || dx + draw_scale > clip_x1 ||
        dy < clip_y0 || dy + draw_scale > clip_y1)
        return;
    if (!fb_base) {
        draw_rect(dx, dy, draw_scale, draw_scale, color);
        return;
    }
    if (draw_scale == 1) {
        if (fb_bytes == 4) {
            ((u32 *)(fb_base + (u32)dy * fb_pitch))[dx] = color;
        } else {
            p = fb_base + (u32)dy * fb_pitch + (u32)dx * 3u;
            p[0] = (u8)color;
            p[1] = (u8)(color >> 8);
            p[2] = (u8)(color >> 16);
        }
        return;
    }
    if (fb_bytes == 4) {
        u32 step = fb_pitch >> 2;
        u32 *row = (u32 *)(fb_base + (u32)dy * fb_pitch) + (u32)dx;
        for (int yy = 0; yy < draw_scale; yy++) {
            u32 *q = row;
            for (int xx = 0; xx < draw_scale; xx++)
                q[xx] = color;
            row += step;
        }
    } else {
        for (int yy = 0; yy < draw_scale; yy++) {
            u8 *q = fb_base + (u32)(dy + yy) * fb_pitch + (u32)dx * 3u;
            for (int xx = 0; xx < draw_scale; xx++) {
                q[0] = (u8)color;
                q[1] = (u8)(color >> 8);
                q[2] = (u8)(color >> 16);
                q += 3;
            }
        }
    }
}

/* Fill a span of already-clipped screen pixels. */
static void draw_span(int sx, int sy, int count, u32 color)
{
    if (!color || count <= 0)
        return;
    if (!fb_base) {
        draw_rect(sx, sy, count, 1, color);
        return;
    }
    if (fb_bytes == 4) {
        u32 *q = (u32 *)(fb_base + (u32)sy * fb_pitch) + (u32)sx;
        for (int i = 0; i < count; i++)
            q[i] = color;
    } else {
        u8 *q = fb_base + (u32)sy * fb_pitch + (u32)sx * 3u;
        for (int i = 0; i < count; i++) {
            q[0] = (u8)color;
            q[1] = (u8)(color >> 8);
            q[2] = (u8)(color >> 16);
            q += 3;
        }
    }
}

static void draw_run(int x, int y, int count, u32 color)
{
    int sx;
    int sy;
    int left;
    int right;

    if (count <= 0 || !color)
        return;
    if (x < 0) {
        count += x;
        x = 0;
    }
    if (count <= 0 || y < 0 || y >= 4096)
        return;
    sx = video_x0 + x * draw_scale;
    sy = video_y0 + y * draw_scale;
    left = clip_x0;
    if (sx > left)
        left = sx;
    right = sx + count * draw_scale;
    if (right > clip_x1)
        right = clip_x1;
    if (right <= left)
        return;
    for (int yy = 0; yy < draw_scale; yy++) {
        int py = sy + yy;
        if (py < clip_y0 || py >= clip_y1)
            continue;
        draw_span(left, py, right - left, color);
    }
}

static void draw_text_cell(int col, int row, char c, unsigned int fg)
{
    api->draw_glyph((unsigned int)col * 12u, (unsigned int)row * 16u,
                    c, fg, 0x00000000u);
}

static void draw_text(int col, int row, const char *text, unsigned int fg)
{
    for (int i = 0; text[i]; i++)
        draw_text_cell(col + i, row, text[i], fg);
}

static const u32 hud_color = 0x0060C8A0u;

/* Labels never change, so they are drawn once here and only the digits are
 * redrawn per frame. */
static void draw_header_labels(void)
{
    draw_text(0, 0, "FPS:", hud_color);
    draw_text(10, 0, "FRAME:", hud_color);
}

static void draw_number(int x, u32 clear_w, u32 value)
{
    char digits[10];
    int n = 0;

    api->fill_rect((unsigned int)x, 0, clear_w, 16u, 0x00000000u);
    if (!value)
        digits[n++] = 0;
    while (value && n < 10) {
        digits[n++] = (char)(value % 10u);
        value /= 10u;
    }
    while (n) {
        draw_pattern(x, 1, hud_digits[(int)digits[--n]], hud_color);
        x += HUD_CW;
    }
}

static void draw_header(u32 frame)
{
    draw_number(HUD_FPS_X, 4u * HUD_CW, fps_value);
    draw_number(HUD_FRAME_X, 8u * HUD_CW, frame);
}

static u32 fps_round(u32 frames, u32 elapsed)
{
    return (frames * 1000u + elapsed / 2u) / elapsed;
}

/* Measure the real presented-frame rate from elapsed uptime instead of the
 * nominal AVI interval. A stall is shown once, then starts a fresh window so
 * playback recovers its live reading immediately after the gap. */
static void update_fps(u32 now, u32 frame_us)
{
    u32 gap;
    u32 elapsed;
    u32 normal_ms;

    if (!fps_have_last) {
        fps_have_last = 1;
        fps_last = now;
        fps_window_start = now;
        fps_frames = 0;
        fps_value = 0;
        return;
    }
    gap = now - fps_last;
    fps_last = now;
    if (!gap)
        return;
    normal_ms = (frame_us + 999u) / 1000u;
    if (gap > normal_ms * 2u) {
        fps_value = fps_round(1u, gap);
        fps_window_start = now;
        fps_frames = 0;
        return;
    }
    fps_frames++;
    elapsed = now - fps_window_start;
    if (!elapsed)
        return;
    fps_value = fps_round(fps_frames, elapsed);
    if (elapsed >= 1000u) {
        fps_window_start = now;
        fps_frames = 0;
    }
}

static void pace_add(u32 *due_ms, u32 *due_rem_us, u32 frame_us)
{
    *due_ms += frame_us / 1000u;
    *due_rem_us += frame_us % 1000u;
    if (*due_rem_us >= 1000u) {
        *due_rem_us -= 1000u;
        (*due_ms)++;
    }
}

static u32 pace_due(u32 due_ms, u32 due_rem_us)
{
    return due_ms + (due_rem_us ? 1u : 0u);
}

/* Poll the keyboard only while waiting for the next frame slot (or once when
 * a slow frame already missed it). Returns 0 when Esc or Q stops playback. */
static int pace_wait(u32 due_ms, u32 due_rem_us)
{
    for (;;) {
        unsigned int key = api->read_key();
        if (key == KEY_ESC || key == KEY_Q || key == 'Q')
            return 0;
        if ((s32)(api->ticks() - pace_due(due_ms, due_rem_us)) >= 0)
            return 1;
    }
}

/* Refill the read-ahead window. Short reads at EOF are normal; callers detect
 * the truncation from the remaining byte count. */
static int stream_fill(u32 offset)
{
    u32 want = STREAM_CACHE;
    int got;

    if (clip_size && offset >= clip_size) {
        stream_off = offset;
        stream_len = 0;
        return 0;
    }
    if (clip_size && offset < clip_size) {
        u32 left = clip_size - offset;
        if (left < want)
            want = left;
    }
    got = api->read_at(clip_path, offset, stream_buf, want);
    if (got < 0) {
        error_add("file read error at offset ");
        error_u32(offset);
        error_add(" (wanted ");
        error_u32(want);
        error_add(" bytes)");
        stream_len = 0;
        return -1;
    }
    stream_off = offset;
    stream_len = (u32)got;
    return 0;
}

/* Sequential access (the whole AVI is read front to back) hits this window, so
 * the kernel only walks the FAT chain once per 64 KiB instead of per chunk.
 * Straddling payloads copy the remaining buffered bytes first and then refill
 * at the next offset, keeping the kernel's sequential cursor moving forward. */
static int read_exact(u32 offset, void *out, u32 len)
{
    u8 *dst = (u8 *)out;

    if (!stream_buf)
        return direct_read(offset, dst, len);

    while (len) {
        u32 delta;
        u32 have;
        u32 take;

        if (offset < stream_off || offset - stream_off >= stream_len) {
            if (stream_fill(offset) != 0)
                return -1;
            if (!stream_len)
                break;
            continue;
        }
        delta = offset - stream_off;
        have = stream_len - delta;
        take = len < have ? len : have;
        memcpy(dst, stream_buf + delta, take);
        offset += take;
        dst += take;
        len -= take;
    }
    if (len) {
        error_add("unexpected end of file at offset ");
        error_u32(offset);
        error_add(" (wanted ");
        error_u32(len);
        error_add(" bytes)");
        return -1;
    }
    return 0;
}

static int chunk_at(u32 offset, u32 end, u8 *id, u32 *data_off,
                    u32 *size, u32 *next)
{
    u8 head[8];

    if (offset > end || end - offset < 8u)
        return 0;
    if (read_exact(offset, head, 8) != 0)
        return -1;
    for (int i = 0; i < 4; i++)
        id[i] = head[i];
    *size = le32(head + 4);
    if (*size > end - (offset + 8u)) {
        error_add("chunk '");
        for (int i = 0; i < 4 && head[i] >= 32u && head[i] < 127u; i++)
            error_ch((char)head[i]);
        error_add("' at offset ");
        error_u32(offset);
        error_add(" declares ");
        error_u32(*size);
        error_add(" bytes past list end ");
        error_u32(end);
        return 0;
    }
    *data_off = offset + 8u;
    *next = offset + 8u + *size;
    if ((*next) & 1u && *next < end)
        (*next)++;
    return 1;
}

static int id_is(const u8 *id, const char *text)
{
    return id[0] == (u8)text[0] && id[1] == (u8)text[1] &&
           id[2] == (u8)text[2] && id[3] == (u8)text[3];
}

static int parse_video_strf(const u8 *data, u32 size, struct avi_info *avi)
{
    u32 compression;
    u32 palette_bytes;

    if (size < 40u) {
        error_add("video strf chunk is only ");
        error_u32(size);
        error_add(" bytes");
        return -1;
    }
    compression = le32(data + 16);
    avi->video.width = (s32)le32(data + 4);
    avi->video.height = (s32)le32(data + 8);
    avi->video.bits = le16(data + 14);
    avi->video.clr_used = le32(data + 32);

    if (avi->video.width <= 0 || avi->video.width > 4096 ||
        avi->video.height == 0 || avi->video.height > 4096 ||
        avi->video.height < -4096) {
        error_add("unsupported video size ");
        error_s32(avi->video.width);
        error_add("x");
        error_s32(avi->video.height);
        return -1;
    }

    if (compression == BI_RGB) {
        if (avi->video.bits != 8u && avi->video.bits != 24u &&
            avi->video.bits != 32u) {
            error_add("unsupported BI_RGB depth ");
            error_u32(avi->video.bits);
            return -1;
        }
        avi->video.codec = CODEC_RGB;
    } else if (compression == BI_RLE8) {
        if (avi->video.bits != 8u) {
            error_add("BI_RLE8 requires 8-bit pixels, got ");
            error_u32(avi->video.bits);
            return -1;
        }
        avi->video.codec = CODEC_RLE;
    } else if (compression == 0x47504A4Du) {
        if (avi->video.height <= 0) {
            error_add("MJPEG requires bottom-up height, got ");
            error_s32(avi->video.height);
            return -1;
        }
        avi->video.codec = CODEC_JPG;
        return 0;
    } else {
        error_add("unsupported video codec ");
        error_hex32(compression);
        return -1;
    }
    if (avi->video.bits != 8u)
        return 0;

    if (!avi->video.clr_used || avi->video.clr_used > 256u)
        avi->video.clr_used = 256u;
    palette_bytes = avi->video.clr_used * 4u;
    if (size < 40u + palette_bytes) {
        error_add("8-bit palette is truncated (needs ");
        error_u32(palette_bytes);
        error_add(" bytes)");
        return -1;
    }
    avi->video.palette = (u8 *)api->alloc(palette_bytes);
    if (!avi->video.palette) {
        error_add("out of memory for ");
        error_u32(palette_bytes);
        error_add("-byte video palette");
        return -1;
    }
    for (u32 i = 0; i < palette_bytes; i++)
        avi->video.palette[i] = data[40u + i];
    return 0;
}

static int walk_list(const u8 *type, u32 start, u32 end,
                     struct avi_info *avi, int depth);

static int parse_strh(const u8 *data, u32 size, int *stream_type)
{
    if (size < 4u) {
        error_add("strh chunk is too short");
        return -1;
    }
    if (data[0] == 'v' && data[1] == 'i' && data[2] == 'd' && data[3] == 's')
        *stream_type = 0;
    else
        *stream_type = -1;
    return 0;
}

static void parse_avih(const u8 *data, u32 size, struct avi_info *avi)
{
    if (size < 40u)
        return;
    avi->frame_us = le32(data);
    avi->avih_width = (s32)le32(data + 32);
    avi->avih_height = (s32)le32(data + 36);
}

static int parse_avi(u32 file_size, struct avi_info *avi)
{
    u8 id[4];
    u8 kind[4];
    u8 word[4];
    u32 riff_size;
    u32 list_size;
    u32 end;
    u32 hdrl_end;
    u32 next;

    error_clear();
    if (file_size < 24u) {
        error_add("AVI file is too short (");
        error_u32(file_size);
        error_add(" bytes)");
        return 0;
    }
    if (read_exact(0, id, 4) != 0 || read_exact(4, word, 4) != 0)
        return -1;
    if (!id_is(id, "RIFF")) {
        error_add("missing RIFF signature");
        return 0;
    }
    riff_size = le32(word);
    if (riff_size < 16u || riff_size > file_size - 8u) {
        error_add("invalid RIFF size ");
        error_u32(riff_size);
        error_add(" for file size ");
        error_u32(file_size);
        return 0;
    }
    end = riff_size + 8u;
    if (read_exact(8, id, 4) != 0)
        return -1;
    if (!id_is(id, "AVI ")) {
        error_add("RIFF form is not AVI");
        return 0;
    }
    if (read_exact(12, id, 4) != 0 || read_exact(16, word, 4) != 0 ||
        read_exact(20, kind, 4) != 0)
        return -1;
    if (!id_is(id, "LIST")) {
        error_add("expected hdrl LIST at offset 12");
        return 0;
    }
    if (!id_is(kind, "hdrl")) {
        error_add("first LIST is not hdrl");
        return 0;
    }
    list_size = le32(word);
    if (list_size < 4u || list_size > end - 20u) {
        error_add("invalid hdrl list size ");
        error_u32(list_size);
        return 0;
    }
    hdrl_end = 20u + list_size;
    if (walk_list(kind, 24u, hdrl_end, avi, 0) != 0)
        return -1;
    next = (hdrl_end + 1u) & ~1u;
    if (next < end && walk_list(kind, next, end, avi, 0) != 0)
        return -1;
    if (!avi->movi_start) {
        error_add("AVI has no movi LIST");
        return 0;
    }
    return 1;
}

static int walk_list(const u8 *type, u32 start, u32 end,
                     struct avi_info *avi, int depth)
{
    u32 offset = start;
    int stream_type = -1;

    if (depth > 8) {
        error_add("LIST nesting is too deep");
        return -1;
    }
    if (type[0] == 'm' && type[1] == 'o' && type[2] == 'v' && type[3] == 'i') {
        if (!avi->movi_start) {
            avi->movi_start = start;
            avi->movi_end = end;
        }
        return 0;
    }

    while (offset + 8u <= end) {
        u8 id[4];
        u32 data_off;
        u32 size;
        u32 next;
        int rc = chunk_at(offset, end, id, &data_off, &size, &next);

        if (rc == 0) {
            if (error_text[0])
                return -1;
            break;
        }
        if (rc < 0)
            return -1;

        if (id_is(id, "LIST")) {
            u8 sub[4];
            if (size < 4u) {
                error_add("LIST chunk at offset ");
                error_u32(offset);
                error_add(" has no list type");
                return -1;
            }
            if (read_exact(data_off, sub, 4) != 0)
                return -1;
            if (walk_list(sub, data_off + 4u, data_off + size, avi,
                          depth + 1) != 0)
                return -1;
        } else if (id_is(id, "avih")) {
            u8 info[64];
            u32 take = size < sizeof(info) ? size : sizeof(info);
            if (take && read_exact(data_off, info, take) != 0)
                return -1;
            parse_avih(info, take, avi);
        } else if (id_is(id, "strh")) {
            u8 header[64];
            u32 take = size < sizeof(header) ? size : sizeof(header);
            if (!take) {
                error_add("strh chunk is empty");
                return -1;
            }
            if (read_exact(data_off, header, take) != 0)
                return -1;
            if (parse_strh(header, take, &stream_type) != 0)
                return -1;
        } else if (id_is(id, "strf")) {
            u8 header[1088];
            u32 take = size < sizeof(header) ? size : sizeof(header);
            if (!take) {
                error_add("strf chunk is empty");
                return -1;
            }
            if (read_exact(data_off, header, take) != 0)
                return -1;
            if (stream_type == 0 && !avi->has_video) {
                if (parse_video_strf(header, take, avi) != 0)
                    return -1;
                avi->has_video = 1;
            }
        }
        offset = next;
    }
    return 0;
}

static int palette_color(const struct video_fmt *vf, int index, u32 *color)
{
    u32 offset;

    if (index < 0 || (u32)index >= vf->clr_used || !vf->palette) {
        error_add("palette index ");
        error_u32((u32)index);
        error_add(" is invalid for ");
        error_u32(vf->clr_used);
        error_add(" palette entries");
        return -1;
    }
    offset = (u32)index * 4u;
    *color = ((u32)vf->palette[offset + 2] << 16) |
             ((u32)vf->palette[offset + 1] << 8) |
             (u32)vf->palette[offset];
    return 0;
}

/* 24- and 32-bit BI_RGB pixels share B,G,R byte order. */
static u32 rgb_color(const u8 *p)
{
    return ((u32)p[2] << 16) | ((u32)p[1] << 8) | (u32)p[0];
}

static int draw_rle8(const u8 *data, u32 size, struct video_fmt *vf)
{
    int x = 0;
    int y;
    int step;
    int stop;
    u32 p = 0;

    if (vf->height > 0) {
        y = vf->height - 1;
        step = -1;
        stop = -1;
    } else {
        y = 0;
        step = 1;
        stop = -vf->height;
    }

    while (p + 1u < size) {
        u8 count = data[p++];
        u8 value = data[p++];

        if (count) {
            u32 color;
            if (palette_color(vf, value, &color) != 0)
                return -1;
            draw_run(x, y, count, color);
            x += count;
            continue;
        }
        if (value == 0) {
            x = 0;
            y += step;
            if (y == stop)
                return 0;
            continue;
        }
        if (value == 1)
            return 0;
        if (value == 2) {
            if (p + 1u >= size) {
                error_add("BI_RLE8 delta escape is truncated at byte ");
                error_u32(p);
                return -1;
            }
            x += (s8)data[p++];
            if (step > 0)
                y += (s8)data[p++];
            else
                y -= (s8)data[p++];
            continue;
        }

        u32 n = value;
        if (p + n > size) {
            error_add("BI_RLE8 literal run at byte ");
            error_u32(p);
            error_add(" needs ");
            error_u32(n);
            error_add(" bytes, only ");
            error_u32(size - p);
            error_add(" available");
            return -1;
        }
        for (u32 i = 0; i < n; i++) {
            u32 color;
            if (palette_color(vf, data[p + i], &color) != 0)
                return -1;
            draw_pixel(x + (int)i, y, color);
        }
        p += n;
        if (n & 1u)
            p++;
        x += (int)n;
    }
    return 0;
}

static int draw_rgb(const u8 *data, u32 size, struct video_fmt *vf)
{
    u32 width = (u32)vf->width;
    u32 height = (u32)(vf->height > 0 ? vf->height : -vf->height);
    u32 bpp = vf->bits / 8u;
    u32 stride = ((width * vf->bits + 31u) / 32u) * 4u;

    if (!width || !height) {
        error_add("BI_RGB frame has zero dimensions");
        return -1;
    }
    for (u32 y = 0; y < height; y++) {
        u32 row = (vf->height > 0) ? (height - 1u - y) : y;
        const u8 *src;
        u32 run_start = 0;
        u32 run_color = 0;

        if (row * stride > size || size - row * stride < width * bpp) {
            error_add("BI_RGB frame is truncated at row ");
            error_u32(y);
            error_add(" (need ");
            error_u32((row + 1u) * stride);
            error_add(" bytes, chunk is ");
            error_u32(size);
            error_add(")");
            return -1;
        }
        src = data + row * stride;
        for (u32 x = 0; x < width; x++) {
            u32 color;
            if (vf->bits == 8u) {
                if (palette_color(vf, src[x], &color) != 0)
                    return -1;
            } else {
                color = rgb_color(src + x * bpp);
            }
            if (x > 0 && color != run_color) {
                draw_run((int)run_start, (int)y, (int)(x - run_start),
                         run_color);
                run_start = x;
            }
            run_color = color;
        }
        if (width)
            draw_run((int)run_start, (int)y, (int)(width - run_start),
                     run_color);
    }
    return 0;
}

/* ------------------------------ baseline JPEG --------------------------- */

static const u8 zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

static const s16 jpeg_cos[8][8] = {
    {  362,  362,  362,  362,  362,  362,  362,  362 },
    {  502,  426,  284,  100, -100, -284, -426, -502 },
    {  473,  196, -196, -473, -473, -196,  196,  473 },
    {  426, -100, -502, -284,  284,  502,  100, -426 },
    {  362, -362, -362,  362,  362, -362, -362,  362 },
    {  284, -502,  100,  426, -426, -100,  502, -284 },
    {  196, -473,  473, -196, -196,  473, -473,  196 },
    {  100, -284,  426, -502,  502, -426,  284, -100 },
};

static void jpeg_fill(struct jpeg *j)
{
    while (j->bit_count <= 24 && !j->marker) {
        u8 byte;

        if (j->pos >= j->size) {
            j->marker = 0xD9;
            break;
        }
        byte = j->data[j->pos];
        if (byte == 0xFFu) {
            u8 follow = (j->pos + 1u < j->size) ? j->data[j->pos + 1u] : 0;
            if (follow == 0x00u) {
                j->pos += 2u;
            } else {
                j->marker = follow ? follow : 0xD9;
                break;
            }
        } else {
            j->pos++;
        }
        j->bits = (j->bits << 8) | byte;
        j->bit_count += 8;
    }
}

static int jpeg_get_bits(struct jpeg *j, int count)
{
    jpeg_fill(j);
    if (j->bit_count < count) {
        j->error = 1;
        return 0;
    }
    j->bit_count -= count;
    return (int)((j->bits >> j->bit_count) & ((1u << count) - 1u));
}

static void jpeg_sync_restart(struct jpeg *j)
{
    j->bit_count = 0;
    j->marker = 0;
    j->error = 0;
    while (j->pos + 1u < j->size) {
        if (j->data[j->pos] != 0xFFu) {
            j->pos++;
            continue;
        }
        u8 marker = j->data[j->pos + 1u];
        if (marker >= 0xD0u && marker <= 0xD7u) {
            j->pos += 2u;
            break;
        }
        j->pos++;
    }
    for (int i = 0; i < j->ncomp; i++)
        j->comp[i].pred = 0;
}

static int jpeg_huff_decode(struct jpeg *j, struct jpeg_huff *table)
{
    int avail;
    u32 peek;

    jpeg_fill(j);
    avail = j->bit_count;
    if (avail > 16)
        avail = 16;
    if (avail <= 0) {
        error_add("truncated or corrupt JPEG entropy data");
        return -1;
    }
    peek = ((j->bits >> (j->bit_count - avail)) &
            ((1u << avail) - 1u)) << (16 - avail);
    for (int len = 1; len <= avail; len++) {
        int code = (int)(peek >> (16 - len));
        if (table->counts[len] && code >= (int)table->mincode[len] &&
            code <= (int)table->maxcode[len]) {
            int index = (int)table->valptr[len] +
                        (code - (int)table->mincode[len]);
            if (index >= 256) {
                error_add("JPEG Huffman table index overflow");
                return -1;
            }
            j->bit_count -= len;
            return table->values[index];
        }
    }
    error_add("invalid JPEG Huffman code");
    return -1;
}

static int jpeg_extend(struct jpeg *j, int bits)
{
    int value;

    if (!bits)
        return 0;
    value = jpeg_get_bits(j, bits);
    if (j->error)
        return 0;
    if (value < (1 << (bits - 1)))
        value -= (1 << bits) - 1;
    return value;
}

static void jpeg_idct(const s32 *input, u8 *output)
{
    s32 work[64];

    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            s32 sum = 0;
            for (int u = 0; u < 8; u++)
                sum += input[y * 8 + u] * jpeg_cos[u][x];
            work[y * 8 + x] = (sum + 512) >> 10;
        }
    }
    for (int x = 0; x < 8; x++) {
        for (int y = 0; y < 8; y++) {
            s32 sum = 0;
            for (int v = 0; v < 8; v++)
                sum += work[v * 8 + x] * jpeg_cos[v][y];
            s32 value = ((sum + 512) >> 10) + 128;
            if (value < 0)
                value = 0;
            if (value > 255)
                value = 255;
            output[y * 8 + x] = (u8)value;
        }
    }
}

static int jpeg_decode_block(struct jpeg *j, int ci, int block)
{
    s32 coefficients[64];
    struct jpeg_huff *table;
    int value;
    int zero_run;
    int size_bits;
    int diff;
    int has_ac = 0;

    for (int i = 0; i < 64; i++)
        coefficients[i] = 0;

    table = &j->dc[j->comp[ci].dc];
    value = jpeg_huff_decode(j, table);
    if (value < 0 || value > 15) {
        if (!error_text[0]) {
            error_add("invalid JPEG DC coefficient size ");
            error_u32((u32)value);
        }
        return -1;
    }
    diff = jpeg_extend(j, value);
    if (j->error) {
        if (!error_text[0])
            error_add("truncated JPEG DC coefficient bits");
        return -1;
    }
    j->comp[ci].pred += diff;
    coefficients[0] = j->comp[ci].pred * (s32)j->qt[j->comp[ci].tq][0];

    table = &j->ac[j->comp[ci].ac];
    for (int k = 1; k < 64;) {
        int symbol = jpeg_huff_decode(j, table);
        if (symbol < 0)
            return -1;
        zero_run = symbol >> 4;
        size_bits = symbol & 15;
        if (!size_bits) {
            if (zero_run != 15)
                break;
            k += 16;
            continue;
        }
        k += zero_run;
        if (k > 63) {
            error_add("JPEG AC coefficient run exceeds block");
            return -1;
        }
        value = jpeg_extend(j, size_bits);
        if (j->error) {
            if (!error_text[0])
                error_add("truncated JPEG AC coefficient bits");
            return -1;
        }
        coefficients[zigzag[k]] = value * (s32)j->qt[j->comp[ci].tq][zigzag[k]];
        has_ac = 1;
        k++;
    }

    if (!has_ac) {
        s32 t = (coefficients[0] * 362 + 512) >> 10;
        s32 v = ((t * 362 + 512) >> 10) + 128;
        if (v < 0)
            v = 0;
        if (v > 255)
            v = 255;
        memset(j->blocks[ci][block], (int)v, 64);
        return 0;
    }

    jpeg_idct(coefficients, j->blocks[ci][block]);
    return 0;
}

static int jpeg_sample(struct jpeg *j, int ci, int x, int y)
{
    int hmax = j->hmax;
    int vmax = j->vmax;
    int hdiv;
    int vdiv;
    int bx;
    int by;
    int block;
    int sx;
    int sy;

    if (hmax < 1)
        hmax = 1;
    if (vmax < 1)
        vmax = 1;
    hdiv = hmax / j->comp[ci].h;
    vdiv = vmax / j->comp[ci].v;
    if (hdiv < 1)
        hdiv = 1;
    if (vdiv < 1)
        vdiv = 1;
    bx = x / hdiv;
    by = y / vdiv;
    sx = bx % (j->comp[ci].h * 8);
    sy = by % (j->comp[ci].v * 8);
    block = (sy / 8) * j->comp[ci].h + sx / 8;
    return j->blocks[ci][block][(sy % 8) * 8 + (sx % 8)];
}

static void jpeg_mcu_done(struct jpeg *j)
{
    if (!j->restart_interval)
        return;
    if (--j->restart_left <= 0) {
        jpeg_sync_restart(j);
        j->restart_left = j->restart_interval;
    }
}

static void jpeg_ycbcr_draw(int dx, int dy, int py, int cb, int cr)
{
    s32 r;
    s32 g;
    s32 b;

    if (cb == 0 && cr == 0) {
        draw_pixel(dx, dy, ((u32)py << 16) | ((u32)py << 8) | (u32)py);
        return;
    }
    r = (s32)py + ((91881 * cr) >> 16);
    g = (s32)py - ((22553 * cb + 46802 * cr) >> 16);
    b = (s32)py + ((116130 * cb) >> 16);
    draw_pixel(dx, dy, (clamp_color(r) << 16) |
                        (clamp_color(g) << 8) | clamp_color(b));
}

static int jpeg_draw_mcu(struct jpeg *j)
{
    int x0 = j->mcu_col * j->mcu_w;
    int y0 = j->mcu_row * j->mcu_h;

    if (j->ncomp == 1) {
        const u8 *blk = j->blocks[0][0];
        for (int y = 0; y < 8; y++) {
            int dy = y0 + y;
            if (dy >= j->height)
                break;
            for (int x = 0; x < 8; x++) {
                int dx = x0 + x;
                u32 v;
                if (dx >= j->width)
                    break;
                v = blk[y * 8 + x];
                draw_pixel(dx, dy, (v << 16) | (v << 8) | v);
            }
        }
        return 0;
    }

    /* Baseline 4:2:0 is what MJPEG encoders produce. One chroma pair covers
     * four luma samples, so the colour maths is shared and only 4 conversions
     * per pixel pair are needed instead of one per pixel. */
    if (j->comp[0].h == 2 && j->comp[0].v == 2 &&
        j->comp[1].h == 1 && j->comp[1].v == 1 &&
        j->comp[2].h == 1 && j->comp[2].v == 1) {
        const u8 *cb = j->blocks[1][0];
        const u8 *cr = j->blocks[2][0];
        for (int by = 0; by < 2; by++) {
            for (int bx = 0; bx < 2; bx++) {
                const u8 *yb = j->blocks[0][by * 2 + bx];
                for (int yy = 0; yy < 8; yy += 2) {
                    int dy = y0 + by * 8 + yy;
                    int cy = (by * 4 + (yy >> 1)) & 7;
                    if (dy >= j->height)
                        continue;
                    for (int xx = 0; xx < 8; xx += 2) {
                        int dx = x0 + bx * 8 + xx;
                        int cx = (bx * 4 + (xx >> 1)) & 7;
                        s32 pcb = (s32)cb[cy * 8 + cx] - 128;
                        s32 pcr = (s32)cr[cy * 8 + cx] - 128;
                        s32 r = (91881 * pcr) >> 16;
                        s32 g = -((22553 * pcb + 46802 * pcr) >> 16);
                        s32 b = (116130 * pcb) >> 16;

                        if (dx >= j->width)
                            continue;
                        for (int sy = 0; sy < 2 && dy + sy < j->height; sy++) {
                            const u8 *row = yb + (yy + sy) * 8 + xx;
                            for (int sx = 0; sx < 2 && dx + sx < j->width; sx++) {
                                s32 py = row[sx];
                                if (pcb == 0 && pcr == 0) {
                                    u32 v = (u32)py;
                                    draw_pixel(dx + sx, dy + sy,
                                               (v << 16) | (v << 8) | v);
                                } else {
                                    draw_pixel(dx + sx, dy + sy,
                                               (u32)(clamp_color(py + r) << 16) |
                                               (u32)(clamp_color(py + g) << 8) |
                                               (u32)clamp_color(py + b));
                                }
                            }
                        }
                    }
                }
            }
        }
        return 0;
    }

    /* Everything else: per-pixel sampling, but written a whole scanline at a
     * time so the framebuffer sees one sequential write per row. */
    for (int y = 0; y < j->mcu_h; y++) {
        int dy = y0 + y;
        int dx_start = x0;
        int dx_end = x0 + j->mcu_w;

        if (dy >= j->height)
            break;
        if (dx_end > j->width)
            dx_end = j->width;
        if (dx_start >= dx_end)
            continue;
        for (int x = dx_start; x < dx_end; x++) {
            int py = jpeg_sample(j, 0, x - x0, y);
            if (j->ncomp == 1) {
                draw_pixel(x, dy, ((u32)py << 16) | ((u32)py << 8) | (u32)py);
            } else {
                jpeg_ycbcr_draw(x, dy, py,
                                jpeg_sample(j, 1, x - x0, y) - 128,
                                jpeg_sample(j, 2, x - x0, y) - 128);
            }
        }
    }
    return 0;
}

static int jpeg_marker(struct jpeg *j, u8 marker)
{
    u16 length;
    int table_id;
    int total;

    if (j->pos + 2u > j->size) {
        error_add("truncated JPEG marker");
        return -1;
    }
    j->pos += 2u;
    if (j->pos + 2u > j->size) {
        error_add("truncated JPEG marker segment length");
        return -1;
    }
    length = be16(j->data + j->pos);
    if (length < 2u || j->pos + length > j->size) {
        error_add("invalid JPEG marker segment length ");
        error_u32(length);
        return -1;
    }

    if (marker == 0xDBu) {
        u32 p = j->pos + 2u;
        u32 end = j->pos + length;
        while (p + 1u < end) {
            table_id = j->data[p++] & 15;
            int precise = (j->data[p - 1] >> 4) & 1;
            if (table_id > 3) {
                error_add("invalid JPEG quantization table id ");
                error_u32((u32)table_id);
                return -1;
            }
            for (int i = 0; i < 64; i++) {
                u32 value;
                if (precise) {
                    if (p + 2u > end) {
                        error_add("truncated 16-bit JPEG quantization table");
                        return -1;
                    }
                    value = ((u32)j->data[p] << 8) | j->data[p + 1];
                    p += 2;
                } else {
                    if (p >= end) {
                        error_add("truncated 8-bit JPEG quantization table");
                        return -1;
                    }
                    value = j->data[p++];
                }
                if (value > 65535u) {
                    error_add("JPEG quantization value out of range");
                    return -1;
                }
                j->qt[table_id][zigzag[i]] = (u16)value;
            }
        }
        j->pos += length;
        return 0;
    }

    if (marker == 0xC4u) {
        u32 p = j->pos + 2u;
        u32 end = j->pos + length;
        while (p < end) {
            int class_id = j->data[p++];
            struct jpeg_huff *table;

            total = 0;

            if (p + 17u > end) {
                error_add("truncated JPEG Huffman table counts");
                return -1;
            }
            if ((class_id >> 4) > 1 || (class_id & 15) > 3) {
                error_add("invalid JPEG Huffman table id ");
                error_u32((u32)class_id);
                return -1;
            }
            table = (class_id >> 4) ? &j->ac[class_id & 15]
                                    : &j->dc[class_id & 15];
            for (int i = 1; i <= 16; i++) {
                table->counts[i] = j->data[p++];
                total += table->counts[i];
            }
            if (total > 256 || p + (u32)total > end) {
                error_add("invalid JPEG Huffman table length (symbols ");
                error_u32((u32)total);
                error_add(")");
                return -1;
            }
            for (int i = 0; i < total; i++)
                table->values[i] = j->data[p++];
            int code = 0;
            int index = 0;
            for (int len = 1; len <= 16; len++) {
                table->mincode[len] = (u16)code;
                code += table->counts[len];
                table->maxcode[len] = (u16)(code - 1);
                table->valptr[len] = (u16)index;
                index += table->counts[len];
                code <<= 1;
            }
        }
        j->pos += length;
        return 0;
    }

    if (marker == 0xC0u) {
        const u8 *p = j->data + j->pos + 2u;
        int precision;
        int count;

        if (length < 8u) {
            error_add("JPEG SOF0 segment is too short");
            return -1;
        }
        precision = p[0];
        j->height = (int)be16(p + 1);
        j->width = (int)be16(p + 3);
        count = p[5];
        if (precision != 8) {
            error_add("unsupported JPEG sample precision ");
            error_u32((u32)precision);
            error_add(" (8-bit required)");
            return -1;
        }
        if (count < 1 || count > 3) {
            error_add("unsupported JPEG component count ");
            error_u32((u32)count);
            return -1;
        }
        if (length < 8u + (u32)count * 3u) {
            error_add("truncated JPEG SOF0 component table");
            return -1;
        }
        if (j->width <= 0 || j->width > 4096 ||
            j->height <= 0 || j->height > 4096) {
            error_add("unsupported JPEG dimensions ");
            error_u32((u32)j->width);
            error_add("x");
            error_u32((u32)j->height);
            return -1;
        }
        j->ncomp = count;
        j->hmax = 1;
        j->vmax = 1;
        for (int i = 0; i < count; i++) {
            const u8 *c = p + 6u + (u32)i * 3u;
            j->comp[i].id = c[0];
            j->comp[i].h = c[1] >> 4;
            j->comp[i].v = c[1] & 15;
            j->comp[i].tq = c[2] & 15;
            if (!j->comp[i].h || !j->comp[i].v ||
                j->comp[i].h > 2 || j->comp[i].v > 2 || j->comp[i].tq > 3) {
                error_add("invalid JPEG component sampling or table id");
                return -1;
            }
            if (j->comp[i].h > j->hmax)
                j->hmax = j->comp[i].h;
            if (j->comp[i].v > j->vmax)
                j->vmax = j->comp[i].v;
        }
        j->mcu_w = j->comp[0].h * 8;
        j->mcu_h = j->comp[0].v * 8;
        j->pos += length;
        return 0;
    }

    if (marker >= 0xC0u && marker <= 0xCFu) {
        error_add("unsupported JPEG frame type ");
        error_hex32((u32)marker);
        return -1;
    }

    j->pos += length;
    return 0;
}

static int jpeg_start_scan(struct jpeg *j)
{
    u16 length;
    const u8 *p;
    int count;

    if (j->pos + 4u > j->size) {
        error_add("truncated JPEG SOS segment");
        return -1;
    }
    j->pos += 2u;
    length = be16(j->data + j->pos);
    if (length < 2u || j->pos + length > j->size) {
        error_add("invalid JPEG SOS segment length ");
        error_u32(length);
        return -1;
    }
    p = j->data + j->pos + 2u;
    count = p[0];
    if (count != j->ncomp || length < 6u + (u32)count * 2u) {
        error_add("invalid JPEG SOS component count/length");
        return -1;
    }
    for (int i = 0; i < count; i++) {
        int id = p[1 + i * 2];
        int tables = p[2 + i * 2];
        int found = -1;
        for (int c = 0; c < j->ncomp; c++) {
            if (j->comp[c].id == id) {
                found = c;
                break;
            }
        }
        if (found < 0) {
            error_add("JPEG SOS references unknown component id ");
            error_u32((u32)id);
            return -1;
        }
        j->comp[found].dc = tables >> 4;
        j->comp[found].ac = tables & 15;
        if (j->comp[found].dc > 3 || j->comp[found].ac > 3) {
            error_add("invalid JPEG SOS Huffman table selection");
            return -1;
        }
    }
    j->pos += length;
    j->bit_count = 0;
    j->marker = 0;
    j->error = 0;
    j->restart_left = j->restart_interval ? j->restart_interval : 0x7FFFFFFF;
    for (int i = 0; i < j->ncomp; i++)
        j->comp[i].pred = 0;
    return 0;
}

static int decode_mjpeg(const u8 *data, u32 size, struct video_fmt *vf)
{
    struct jpeg *j = &jpeg_state;
    int mcu_cols;
    int mcu_rows;
    int have_sof = 0;
    int have_scan = 0;

    memset(j, 0, sizeof(*j));
    j->data = data;
    j->size = size;
    j->pos = 0;

    while (j->pos + 1u < size) {
        u8 marker;
        if (data[j->pos] != 0xFFu) {
            j->pos++;
            continue;
        }
        marker = data[j->pos + 1u];
        while (marker == 0xFFu && j->pos + 2u < size) {
            j->pos++;
            marker = data[j->pos + 1u];
        }
        if (marker == 0xD8u) {
            j->pos += 2u;
            continue;
        }
        if (marker == 0xD9u)
            break;
        if (marker == 0xDAu) {
            if (jpeg_start_scan(j) != 0)
                goto bad;
            have_scan = 1;
            break;
        }
        if (marker == 0xDDu) {
            if (j->pos + 6u > size) {
                error_add("truncated JPEG DRI segment");
                goto bad;
            }
            j->restart_interval = (int)be16(data + j->pos + 4u);
            j->pos += 6u;
            continue;
        }
        if ((marker >= 0xD0u && marker <= 0xD7u) || marker == 0x01u) {
            j->pos += 2u;
            continue;
        }
        if (marker == 0xC0u) {
            if (jpeg_marker(j, marker) != 0)
                goto bad;
            have_sof = 1;
            continue;
        }
        if (marker == 0xC4u || marker == 0xDBu) {
            if (jpeg_marker(j, marker) != 0)
                goto bad;
            continue;
        }
        if ((marker >= 0xE0u && marker <= 0xEFu) || marker == 0xFEu) {
            if (j->pos + 4u > size) {
                error_add("truncated JPEG APP/COM marker segment");
                goto bad;
            }
            u16 length = be16(data + j->pos + 2u);
            if (length < 2u || j->pos + 2u + length > size) {
                error_add("invalid JPEG APP/COM segment length ");
                error_u32(length);
                goto bad;
            }
            j->pos += 2u + length;
            continue;
        }
        if ((marker >= 0xC1u && marker <= 0xCFu) &&
            marker != 0xC4u && marker != 0xC8u && marker != 0xCCu) {
            error_add("unsupported JPEG frame type marker ");
            error_hex32((u32)marker);
            goto bad;
        }
        j->pos += 2u;
    }

    if (!have_sof) {
        error_add("MJPEG frame has no SOF0 header");
        goto bad;
    }
    if (!have_scan) {
        error_add("MJPEG frame has no SOS scan header");
        goto bad;
    }
    if (vf->width != j->width || vf->height != j->height) {
        vf->width = j->width;
        vf->height = j->height;
    }
    mcu_cols = (j->width + j->mcu_w - 1) / j->mcu_w;
    mcu_rows = (j->height + j->mcu_h - 1) / j->mcu_h;
    if (!mcu_cols || !mcu_rows) {
        error_add("JPEG frame has invalid MCU geometry");
        goto bad;
    }

    for (j->mcu_row = 0; j->mcu_row < mcu_rows; j->mcu_row++) {
        for (j->mcu_col = 0; j->mcu_col < mcu_cols; j->mcu_col++) {
            for (int c = 0; c < j->ncomp; c++) {
                int blocks = j->comp[c].h * j->comp[c].v;
                for (int b = 0; b < blocks; b++) {
                    if (jpeg_decode_block(j, c, b) != 0) {
                        if (!error_text[0])
                            error_add("JPEG block decode failed");
                        goto bad;
                    }
                }
            }
            if (jpeg_draw_mcu(j) != 0) {
                if (!error_text[0])
                    error_add("JPEG pixel reconstruction failed");
                goto bad;
            }
            jpeg_mcu_done(j);
        }
    }
    return 0;

bad:
    if (!error_text[0])
        error_add("invalid MJPEG frame");
    return -1;
}

/* ------------------------------- playback ------------------------------- */

static int fit_scale(int width, int height)
{
    int area_w = (int)screen_w;
    int area_h = (int)screen_h - 16;
    int scale = 1;

    if (height < 0)
        height = -height;
    if (area_h < 16)
        return 1;
    while (width * (scale + 1) <= area_w && height * (scale + 1) <= area_h)
        scale++;
    return scale;
}

static void prepare_geometry(struct video_fmt *vf)
{
    int vw;
    int vh;
    int height = vf->height < 0 ? -vf->height : vf->height;

    draw_scale = fit_scale(vf->width, height);
    vw = vf->width * draw_scale;
    vh = height * draw_scale;
    video_x0 = ((int)screen_w - vw) / 2;
    video_y0 = 16 + ((int)screen_h - 16 - vh) / 2;
    /* Pixel writes must stay clear of the header strip. */
    clip_x0 = video_x0;
    clip_y0 = video_y0;
    clip_x1 = video_x0 + vw;
    clip_y1 = video_y0 + vh;
    if (clip_x0 < 0)
        clip_x0 = 0;
    if (clip_x1 > (int)screen_w)
        clip_x1 = (int)screen_w;
    if (clip_y0 < 16)
        clip_y0 = 16;
    if (clip_y1 > (int)screen_h)
        clip_y1 = (int)screen_h;
}

static const char *codec_name(u32 codec)
{
    if (codec == CODEC_RGB)
        return "BI_RGB";
    if (codec == CODEC_RLE)
        return "BI_RLE8";
    if (codec == CODEC_JPG)
        return "MJPEG";
    return "unknown";
}

static int draw_video_frame(const u8 *data, u32 size, struct video_fmt *vf)
{
    if (vf->codec == CODEC_RLE)
        return draw_rle8(data, size, vf);
    if (vf->codec == CODEC_JPG)
        return decode_mjpeg(data, size, vf);
    if (vf->codec == CODEC_RGB)
        return draw_rgb(data, size, vf);
    error_add("unsupported video codec in stream");
    return -1;
}

static void stop_clip(void)
{
    api->fill_rect(0, 0, screen_w, screen_h, 0x00000000u);
    if (api->clear)
        api->clear();
}

int tool_main(struct tat_api *tool_api, int argc, char **argv)
{
    struct avi_info avi;
    unsigned int bpp = 0;
    unsigned int pitch = 0;
    u32 frame = 0;
    u32 offset;
    int parsed;
    int status = 0;

    api = tool_api;
    error_clear();
    if (argc < 2 || !argv[1] || !argv[1][0]) {
        error_add("usage: playvideo <path>");
        error_emit();
        return 1;
    }
    if (!api->read_at || !api->file_size || !api->fill_rect ||
        !api->draw_glyph || !api->read_key || !api->alloc || !api->free ||
        !api->get_screen_info || !api->ticks) {
        error_add("graphics, file and memory APIs are required");
        error_emit();
        return 1;
    }
    if (api->get_screen_info(&screen_w, &screen_h, &bpp, &pitch) != 0) {
        error_add("framebuffer console is not available");
        error_emit();
        return 1;
    }
    if (screen_w < 96u || screen_h < 64u) {
        error_add("framebuffer console ");
        error_u32(screen_w);
        error_add("x");
        error_u32(screen_h);
        error_add(" is too small (need at least 96x64)");
        error_emit();
        return 1;
    }

    fb_pitch = pitch;
    fb_bytes = bpp / 8u;
    fb_base = 0;
    if (api->framebuffer_addr && (bpp == 24u || bpp == 32u)) {
        unsigned int addr = api->framebuffer_addr();
        if (addr)
            fb_base = (u8 *)addr;
    }

    clip_path = argv[1];
    clip_size = api->file_size(clip_path);
    if (!clip_size) {
        error_add("cannot open '");
        error_add(clip_path);
        error_add("' (missing or empty)");
        error_emit();
        return 1;
    }

    /* One 64 KiB read-ahead window turns thousands of FAT chain walks into
     * a handful of large sequential reads. */
    stream_buf = (u8 *)api->alloc(STREAM_CACHE);
    stream_off = 0;
    stream_len = 0;

    for (u32 i = 0; i < sizeof(avi); i++)
        ((u8 *)&avi)[i] = 0;
    api->fill_rect(0, 0, screen_w, screen_h, 0x00000000u);

    error_clear();
    parsed = parse_avi(clip_size, &avi);
    if (parsed <= 0) {
        if (!error_text[0])
            error_add(parsed < 0 ? "failed to read the AVI header"
                                 : "not a readable RIFF AVI");
        status = 1;
    } else if (!avi.has_video || avi.video.width <= 0 || avi.video.height == 0) {
        error_add("AVI has no supported video stream (MJPEG, BI_RGB, BI_RLE8)");
        status = 1;
    }

    if (status == 0) {
        u32 frame_us = avi.frame_us ? avi.frame_us : 66667u;
        u32 pace_ms = 0;
        u32 pace_rem_us = 0;
        int pace_started = 0;

        if (frame_us < 1000u)
            frame_us = 1000u;
        if (frame_us > 1000000u)
            frame_us = 1000000u;

        prepare_geometry(&avi.video);
        fps_value = 0;
        fps_frames = 0;
        fps_last = 0;
        fps_window_start = 0;
        fps_have_last = 0;
        draw_header_labels();
        draw_header(0);

        /* Reusable buffer for video frame payloads. */
        frame_buf = (u8 *)api->alloc(32u * 1024u);
        frame_cap = frame_buf ? 32u * 1024u : 0;

        offset = avi.movi_start;

        while (offset + 8u <= avi.movi_end) {
            u8 id[4];
            u32 data_off;
            u32 size;
            u32 next;
            u32 chunk_off = offset;
            u32 presented;
            u32 now;
            unsigned int key;
            int rc;

            key = api->read_key();
            if (key == KEY_ESC || key == KEY_Q || key == 'Q')
                break;

            error_clear();
            rc = chunk_at(offset, avi.movi_end, id, &data_off, &size, &next);
            if (rc < 0) {
                status = 1;
                break;
            }
            if (rc == 0) {
                if (error_text[0])
                    status = 1;
                break;
            }
            offset = next;

            if (id_is(id, "LIST")) {
                u8 kind[4];
                if (size >= 4u) {
                    if (read_exact(data_off, kind, 4) != 0) {
                        status = 1;
                        break;
                    }
                    if (id_is(kind, "rec ")) {
                        offset = data_off + 4u;
                        continue;
                    }
                }
            }

            if (id_is(id, "00dc") || id_is(id, "00db")) {
                int drawn;

                if (size == 0u)
                    continue;
                if (size > VIDEO_CHUNK_LIMIT) {
                    error_add("video frame at offset ");
                    error_u32(chunk_off);
                    error_add(" is ");
                    error_u32(size);
                    error_add(" bytes (limit ");
                    error_u32(VIDEO_CHUNK_LIMIT);
                    error_add(")");
                    status = 1;
                    break;
                }
                if (!frame_buf || size > frame_cap) {
                    u32 cap = size > 32u * 1024u ? size : 32u * 1024u;
                    if (frame_buf)
                        api->free(frame_buf);
                    frame_buf = (u8 *)api->alloc(cap);
                    frame_cap = frame_buf ? cap : 0;
                    if (!frame_buf) {
                        error_add("out of memory for ");
                        error_u32(cap);
                        error_add("-byte frame buffer");
                        status = 1;
                        break;
                    }
                }
                if (read_exact(data_off, frame_buf, size) != 0) {
                    error_add(" while reading video frame payload (chunk offset ");
                    error_u32(chunk_off);
                    error_add(")");
                    status = 1;
                    break;
                }
                error_clear();
                drawn = draw_video_frame(frame_buf, size, &avi.video);
                if (drawn != 0) {
                    if (!error_text[0])
                        error_add("invalid video frame");
                    error_add(" (frame ");
                    error_u32(frame + 1u);
                    error_add(", codec ");
                    error_add(codec_name(avi.video.codec));
                    error_add(", chunk offset ");
                    error_u32(chunk_off);
                    error_add(")");
                    status = 1;
                    break;
                }

                presented = api->ticks();
                frame++;
                update_fps(presented, frame_us);
                draw_header(frame);

                /* Fixed-rate clock with fractional microseconds so a 66 667 us
                 * frame period does not drift. The first slot starts after the
                 * startup frame is presented so decode time cannot shorten it.
                 * Every following frame owns one slot; if decode or a disk
                 * stall misses it, re-base to now instead of playing a burst
                 * of catch-up frames. */
                if (!pace_started) {
                    pace_started = 1;
                    pace_ms = presented;
                    pace_rem_us = 0;
                }
                pace_add(&pace_ms, &pace_rem_us, frame_us);
                now = api->ticks();
                if ((s32)(now - pace_due(pace_ms, pace_rem_us)) >= 0) {
                    pace_ms = now;
                    pace_rem_us = 0;
                }
                if (!pace_wait(pace_ms, pace_rem_us))
                    goto playback_done;
            }
        }
    playback_done:;
    }

    if (frame_buf)
        api->free(frame_buf);
    frame_buf = 0;
    if (stream_buf)
        api->free(stream_buf);
    stream_buf = 0;
    if (avi.video.palette)
        api->free(avi.video.palette);
    stop_clip();
    if (status)
        error_emit();
    return status;
}