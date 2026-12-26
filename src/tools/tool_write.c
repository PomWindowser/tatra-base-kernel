/*
 * write.tat - Full-screen text editor.
 * Usage: write [filename]
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

#define TEXT_MAX 32768
#define NAME_MAX 128

#define KEY_ESC   0x1Bu
#define KEY_UP    0x100u
#define KEY_DOWN  0x101u
#define KEY_LEFT  0x103u
#define KEY_RIGHT 0x104u
#define KEY_F2    0x105u
#define KEY_F3    0x106u
#define KEY_F4    0x107u
#define KEY_F5    0x108u

#define COLOR_BG      0x00000000u
#define COLOR_FG      0x00D8E0E8u
#define COLOR_DIM     0x008090A0u
#define COLOR_ACCENT  0x0060C8A0u
#define COLOR_BAR_FG  0x00FFFFFFu
#define COLOR_CURSOR  0x00FFFFFFu

static struct tat_api *api;
static unsigned int screen_w;
static unsigned int screen_h;
static int cols;
static int rows;
static char text[TEXT_MAX];
static unsigned int text_len;
static unsigned int cursor;
static int scroll_top;
static int view_col;
static char filename[NAME_MAX];
static int modified;
static char message[96];

static int t_len(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static void t_copy(char *dst, const char *src, int cap)
{
    int i = 0;
    if (!dst || cap <= 0)
        return;
    if (src) {
        while (src[i] && i + 1 < cap) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void cell(int row, int col, char ch, unsigned int fg)
{
    api->draw_glyph((unsigned int)col * 12u, (unsigned int)row * 16u, ch,
                    fg, COLOR_BG);
}

static void block_cell(int row, int col, char ch)
{
    api->draw_glyph((unsigned int)col * 12u, (unsigned int)row * 16u, ch,
                    COLOR_BG, COLOR_CURSOR);
}

static void clear_screen(void)
{
    api->fill_rect(0, 0, screen_w, screen_h, COLOR_BG);
}

static void text_row(int row, const char *s, unsigned int fg)
{
    int len = t_len(s ? s : "");
    for (int c = 0; c < cols; c++) {
        char ch = (s && c < len) ? s[c] : ' ';
        cell(row, c, ch, fg);
    }
}

static int line_bounds(int target, unsigned int *start_out,
                       unsigned int *end_out)
{
    int line = 0;
    unsigned int pos = 0;
    unsigned int start;

    while (line < target) {
        if (pos >= text_len)
            return 0;
        while (pos < text_len && text[pos] != '\n')
            pos++;
        if (pos >= text_len)
            return 0;
        pos++;
        line++;
    }
    start = pos;
    while (pos < text_len && text[pos] != '\n')
        pos++;
    *start_out = start;
    *end_out = pos;
    return 1;
}

static void draw_text_row(int row)
{
    unsigned int start = 0;
    unsigned int end = 0;
    unsigned int len;
    int has_line;

    has_line = line_bounds(scroll_top + row, &start, &end);
    len = has_line ? end - start : 0;
    for (int c = 0; c < cols; c++) {
        int index = view_col + c;
        char ch = ' ';
        if (has_line && index >= 0 && (unsigned int)index < len)
            ch = text[start + (unsigned int)index];
        cell(row, c, ch, COLOR_FG);
    }
}

static void render_text_all(void)
{
    int text_rows = rows - 2;
    for (int row = 0; row < text_rows; row++)
        draw_text_row(row);
}

static void status_row(void)
{
    char line[NAME_MAX + 96];
    int used = 0;
    int n;
    int line_no;
    int col_no;
    int msg_start = -1;

    if (filename[0]) {
        t_copy(line, filename, sizeof(line));
        used = t_len(line);
    } else {
        t_copy(line, "[No Name]", sizeof(line));
        used = t_len(line);
    }
    line_no = 0;
    col_no = 0;
    for (unsigned int i = 0; i < cursor; i++) {
        if (text[i] == '\n') {
            line_no++;
            col_no = 0;
        } else {
            col_no++;
        }
    }
    n = 0;
    {
        char tmp[64];
        n = 0;
        tmp[n++] = ' ';
        tmp[n++] = ' ';
        tmp[n++] = 'L';
        tmp[n++] = 'n';
        tmp[n++] = ' ';
        {
            char digits[12];
            int d = 0;
            unsigned int v = (unsigned int)(line_no + 1);
            do {
                digits[d++] = (char)('0' + (v % 10u));
                v /= 10u;
            } while (v);
            while (d > 0)
                tmp[n++] = digits[--d];
        }
        tmp[n++] = ',';
        tmp[n++] = ' ';
        tmp[n++] = 'C';
        tmp[n++] = 'o';
        tmp[n++] = 'l';
        tmp[n++] = ' ';
        {
            char digits[12];
            int d = 0;
            unsigned int v = (unsigned int)(col_no + 1);
            do {
                digits[d++] = (char)('0' + (v % 10u));
                v /= 10u;
            } while (v);
            while (d > 0)
                tmp[n++] = digits[--d];
        }
        if (modified) {
            tmp[n++] = ' ';
            tmp[n++] = '*';
        }
        tmp[n] = '\0';
        for (int i = 0; i < n && used + 1 < (int)sizeof(line); i++)
            line[used++] = tmp[i];
    }
    if (message[0]) {
        if (used + 3 < (int)sizeof(line)) {
            line[used++] = ' ';
            line[used++] = '|';
            line[used++] = ' ';
        }
        msg_start = used;
        for (int i = 0; message[i] && used + 1 < (int)sizeof(line); i++)
            line[used++] = message[i];
    }
    line[used] = '\0';
    for (int c = 0; c < cols; c++) {
        char ch = c < used ? line[c] : ' ';
        unsigned int fg = (msg_start >= 0 && c >= msg_start)
                              ? COLOR_ACCENT : COLOR_DIM;
        cell(rows - 2, c, ch, fg);
    }
}

static void bar_row(void)
{
    const char *bar = "F2 Help | F3 Save | F4 Load | F5 Exit";
    int len = t_len(bar);

    for (int c = 0; c < cols; c++) {
        char ch = ' ';
        if (c >= 2 && c - 2 < len)
            ch = bar[c - 2];
        cell(rows - 1, c, ch, COLOR_BAR_FG);
    }
}

static void cursor_pos(int *line_out, int *col_out)
{
    int line = 0;
    int col = 0;
    for (unsigned int i = 0; i < cursor; i++) {
        if (text[i] == '\n') {
            line++;
            col = 0;
        } else {
            col++;
        }
    }
    *line_out = line;
    *col_out = col;
}

static char cursor_char(unsigned int pos)
{
    if (pos < text_len && text[pos] != '\n')
        return text[pos];
    return ' ';
}

static void draw_cursor(void)
{
    int line;
    int col;
    int row;
    int c;

    cursor_pos(&line, &col);
    row = line - scroll_top;
    c = col - view_col;
    if (row < 0 || row >= rows - 2 || c < 0 || c >= cols)
        return;
    block_cell(row, c, cursor_char(cursor));
}

static void restore_cursor_cell(int line, int col, unsigned int pos)
{
    int row = line - scroll_top;
    int c = col - view_col;
    char ch = ' ';

    if (row < 0 || row >= rows - 2 || c < 0 || c >= cols)
        return;
    if (pos < text_len && text[pos] != '\n')
        ch = text[pos];
    cell(row, c, ch, COLOR_FG);
}

static void update_scroll(void)
{
    int line;
    int col;
    int text_rows = rows - 2;

    cursor_pos(&line, &col);
    if (scroll_top > line)
        scroll_top = line;
    if (line >= scroll_top + text_rows)
        scroll_top = line - text_rows + 1;
    if (scroll_top < 0)
        scroll_top = 0;
    if (view_col > col)
        view_col = col;
    if (col >= view_col + cols)
        view_col = col - cols + 1;
    if (view_col < 0)
        view_col = 0;
}

static void render_full(void)
{
    render_text_all();
    draw_cursor();
    status_row();
    bar_row();
}

static int insert_char(char c)
{
    if (text_len >= TEXT_MAX - 1u)
        return 0;
    for (unsigned int i = text_len; i > cursor; i--)
        text[i] = text[i - 1u];
    text[cursor] = c;
    cursor++;
    text_len++;
    modified = 1;
    return 1;
}

static int backspace(void)
{
    if (cursor == 0)
        return 0;
    for (unsigned int i = cursor - 1u; i + 1u < text_len; i++)
        text[i] = text[i + 1u];
    cursor--;
    text_len--;
    modified = 1;
    return 1;
}

static void move_up(void)
{
    int line;
    int col;
    unsigned int start;
    unsigned int prev_end;
    unsigned int prev_start;
    unsigned int prev_len;
    unsigned int target;

    cursor_pos(&line, &col);
    if (line <= 0)
        return;
    start = cursor;
    while (start > 0 && text[start - 1u] != '\n')
        start--;
    prev_end = start - 1u;
    prev_start = prev_end;
    while (prev_start > 0 && text[prev_start - 1u] != '\n')
        prev_start--;
    prev_len = prev_end - prev_start;
    target = (unsigned int)col < prev_len ? (unsigned int)col : prev_len;
    cursor = prev_start + target;
}

static void move_down(void)
{
    int line;
    int col;
    unsigned int cur_start;
    unsigned int cur_end;
    unsigned int next_start;
    unsigned int next_end;
    unsigned int next_len;
    unsigned int target;

    cursor_pos(&line, &col);
    (void)line;
    cur_start = cursor;
    while (cur_start > 0 && text[cur_start - 1u] != '\n')
        cur_start--;
    cur_end = cur_start;
    while (cur_end < text_len && text[cur_end] != '\n')
        cur_end++;
    if (cur_end >= text_len)
        return;
    next_start = cur_end + 1u;
    next_end = next_start;
    while (next_end < text_len && text[next_end] != '\n')
        next_end++;
    next_len = next_end - next_start;
    target = (unsigned int)col < next_len ? (unsigned int)col : next_len;
    cursor = next_start + target;
}

static void prompt_row(const char *label, const char *buf, int len)
{
    int prefix = t_len(label);

    for (int c = 0; c < cols; c++) {
        char ch = ' ';
        unsigned int fg = COLOR_FG;
        if (c < prefix) {
            ch = label[c];
        } else if (c >= prefix && c < prefix + len) {
            ch = buf[c - prefix];
        } else if (c == prefix + len) {
            block_cell(rows - 2, c, ' ');
            continue;
        }
        cell(rows - 2, c, ch, fg);
    }
}

static int prompt_input(const char *label, char *buf, int cap)
{
    int len = t_len(buf);
    int key;

    for (;;) {
        prompt_row(label, buf, len);
        key = 0;
        while (!key)
            key = (int)api->read_key();
        if (key == KEY_ESC)
            return 0;
        if (key == '\n' || key == '\r') {
            buf[len] = '\0';
            return len > 0 ? 1 : 0;
        }
        if (key == 0x08 || key == 0x7F) {
            if (len > 0)
                len--;
            buf[len] = '\0';
            continue;
        }
        if (key >= 32 && key < 127 && len + 1 < cap) {
            buf[len++] = (char)key;
            buf[len] = '\0';
        }
    }
}

static void show_help(void)
{
    for (int row = 0; row < rows; row++)
        text_row(row, "", COLOR_FG);
    text_row(2, "Tatra Write - Help", COLOR_ACCENT);
    text_row(4, "Type text normally. Enter inserts a newline.", COLOR_FG);
    text_row(5, "Backspace deletes before the cursor.", COLOR_FG);
    text_row(6, "Arrow keys move the block cursor; Up/Down scroll vertically.",
             COLOR_FG);
    text_row(7, "F2 Help | F3 Save | F4 Load | F5 Exit", COLOR_FG);
    text_row(9, "Press any key to return to the editor.", COLOR_DIM);
    for (;;) {
        unsigned int key = api->read_key();
        if (key)
            return;
    }
}

static int load_file(const char *name)
{
    int got;

    if (!api->read_file || !name || !name[0])
        return -1;
    got = api->read_file(name, text, TEXT_MAX - 1u);
    if (got < 0)
        return -1;
    {
        unsigned int i;
        unsigned int out = 0;
        for (i = 0; i < (unsigned int)got; i++) {
            if (text[i] == '\r')
                continue;
            if (text[i] == '\t') {
                text[out++] = ' ';
            } else {
                text[out++] = text[i];
            }
        }
        text_len = out;
    }
    cursor = 0;
    scroll_top = 0;
    view_col = 0;
    modified = 0;
    t_copy(filename, name, sizeof(filename));
    return 0;
}

static int save_file(const char *name)
{
    if (!api->write_file || !name || !name[0])
        return -1;
    if (api->write_file(name, text, text_len, 0) != 0)
        return -1;
    t_copy(filename, name, sizeof(filename));
    modified = 0;
    return 0;
}

int tool_main(struct tat_api *tool_api, int argc, char **argv)
{
    unsigned int bpp = 0;
    unsigned int pitch = 0;

    api = tool_api;
    if (!api->get_screen_info || !api->draw_glyph || !api->fill_rect ||
        !api->read_key) {
        api->print("write: graphics API unavailable\n");
        return 1;
    }
    if (api->get_screen_info(&screen_w, &screen_h, &bpp, &pitch) != 0) {
        api->print("write: framebuffer console required\n");
        return 1;
    }
    (void)bpp;
    (void)pitch;
    cols = (int)(screen_w / 12u);
    rows = (int)(screen_h / 16u);
    if (cols < 24 || rows < 8) {
        api->print("write: screen is too small\n");
        return 1;
    }

    text_len = 0;
    cursor = 0;
    scroll_top = 0;
    view_col = 0;
    modified = 0;
    filename[0] = '\0';
    message[0] = '\0';

    if (argc > 1 && argv[1] && argv[1][0]) {
        t_copy(filename, argv[1], sizeof(filename));
        if (api->exists && api->exists(filename)) {
            if (load_file(filename) != 0)
                t_copy(message, "Load failed", sizeof(message));
        }
    }

    update_scroll();
    clear_screen();
    render_full();

    for (;;) {
        unsigned int key = 0;
        int old_line;
        int old_col;
        unsigned int old_cursor;
        int old_scroll;
        int old_view;
        int new_line;
        int new_col;
        int text_changed = 0;
        int struct_changed = 0;

        while (!key)
            key = api->read_key();
        message[0] = '\0';

        if (key == KEY_F2) {
            show_help();
            clear_screen();
            update_scroll();
            render_full();
            continue;
        }
        if (key == KEY_F3) {
            char buf[NAME_MAX];
            int accepted;
            t_copy(buf, filename, sizeof(buf));
            accepted = prompt_input("Save as: ", buf, (int)sizeof(buf));
            clear_screen();
            if (accepted) {
                if (save_file(buf) == 0)
                    t_copy(message, "Saved", sizeof(message));
                else
                    t_copy(message, "Save failed", sizeof(message));
            }
            update_scroll();
            render_full();
            continue;
        }
        if (key == KEY_F4) {
            char buf[NAME_MAX];
            int accepted;
            buf[0] = '\0';
            accepted = prompt_input("Load: ", buf, (int)sizeof(buf));
            clear_screen();
            if (accepted) {
                if (load_file(buf) == 0)
                    t_copy(message, "Loaded", sizeof(message));
                else
                    t_copy(message, "Load failed", sizeof(message));
            }
            update_scroll();
            render_full();
            continue;
        }
        if (key == KEY_F5) {
            api->clear();
            return 0;
        }

        cursor_pos(&old_line, &old_col);
        old_cursor = cursor;
        old_scroll = scroll_top;
        old_view = view_col;

        if (key == KEY_UP) {
            move_up();
        } else if (key == KEY_DOWN) {
            move_down();
        } else if (key == KEY_LEFT) {
            if (cursor > 0)
                cursor--;
        } else if (key == KEY_RIGHT) {
            if (cursor < text_len)
                cursor++;
        } else if (key == 0x08 || key == 0x7F) {
            int join = cursor > 0 && text[cursor - 1u] == '\n';
            if (backspace()) {
                text_changed = 1;
                struct_changed = join;
            }
        } else if (key == '\n' || key == '\r') {
            if (insert_char('\n')) {
                text_changed = 1;
                struct_changed = 1;
            }
        } else if (key == '\t') {
            for (int i = 0; i < 4; i++)
                if (insert_char(' '))
                    text_changed = 1;
        } else if (key >= 32 && key < 127) {
            if (insert_char((char)key))
                text_changed = 1;
        }

        update_scroll();
        cursor_pos(&new_line, &new_col);

        if (scroll_top != old_scroll || view_col != old_view) {
            render_text_all();
            draw_cursor();
            status_row();
        } else if (text_changed) {
            if (struct_changed) {
                int first_line = old_line < new_line ? old_line : new_line;
                int first_row = first_line - scroll_top;
                if (first_row < 0)
                    first_row = 0;
                for (int row = first_row; row < rows - 2; row++)
                    draw_text_row(row);
            } else {
                int row = new_line - scroll_top;
                if (row >= 0 && row < rows - 2)
                    draw_text_row(row);
            }
            draw_cursor();
            status_row();
        } else {
            if (old_line != new_line || old_col != new_col) {
                restore_cursor_cell(old_line, old_col, old_cursor);
                draw_cursor();
            }
            status_row();
        }
    }
}
