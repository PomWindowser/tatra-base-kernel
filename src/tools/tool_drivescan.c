/*
 * drivescan.tat - List attached storage with its drive letter and type.
 *
 * Hidden and locked volumes such as R: stay out of the normal listing; the
 * kernel drive_list call filters them out before the tool prints anything.
 * When a hidden volume is reachable (recovery shell or published policy), its
 * state is shown only through the flag tags, never a hardcoded type word.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

/* The fixed columns plus the longest normal capacity and status tags fit in
 * an 80-column console, so a published recovery drive stays on one line. */
#define COL_LETTER 5
#define COL_TYPE   17
#define COL_LABEL  15
#define SCAN_LINE_W 80

static unsigned int text_len(const char *text)
{
    unsigned int n = 0;
    if (!text)
        return 0;
    while (text[n])
        n++;
    return n;
}

static unsigned int print_padded(struct tat_api *api, const char *text,
                                 unsigned int width)
{
    unsigned int i = 0;
    if (!text)
        text = "";
    while (text[i] && i < width) {
        api->putchar(text[i]);
        i++;
    }
    while (i < width) {
        api->putchar(' ');
        i++;
    }
    return width;
}

static unsigned int print_u32_len(struct tat_api *api, unsigned int value)
{
    char digits[12];
    unsigned int n = 0;
    if (value == 0) {
        api->putchar('0');
        return 1;
    }
    while (value) {
        digits[n++] = (char)('0' + value % 10u);
        value /= 10u;
    }
    {
        unsigned int i = n;
        while (i--)
            api->putchar(digits[i]);
    }
    return n;
}

static unsigned int print_sectors(struct tat_api *api, unsigned int sectors)
{
    unsigned int mb = sectors / 2048u;
    unsigned int len = print_u32_len(api, sectors);
    api->print(" sectors");
    len += 8u;
    if (mb) {
        api->print(" (~");
        len += 3u;
        len += print_u32_len(api, mb);
        api->print(" MiB)");
        len += 5u;
    }
    return len;
}

/* Status tags come from the drive flags, never from the type string. A
 * published volume therefore loses its hidden tag completely. Each tag is
 * kept whole: if it does not fit on the current line it starts a new one
 * instead of being split like the old clipped "(hidd" column. */
static void print_tag(struct tat_api *api, unsigned int *col, const char *tag)
{
    unsigned int len = text_len(tag);
    if (*col && *col + len > SCAN_LINE_W) {
        api->putchar('\n');
        *col = 0;
    }
    api->print(tag);
    *col += len;
}

static void print_status_tags(struct tat_api *api, unsigned int *col,
                              unsigned int flags)
{
    if (flags & TAT_DRIVE_HIDDEN)
        print_tag(api, col, " [hidden]");
    if (flags & TAT_DRIVE_LOCKED)
        print_tag(api, col, " [locked]");
    if (flags & (TAT_DRIVE_SYSTEM | TAT_DRIVE_CRITICAL))
        print_tag(api, col, " [system]");
    if (flags & TAT_DRIVE_RECOVERY)
        print_tag(api, col, " [recovery]");
    if (flags & TAT_DRIVE_REMOVABLE)
        print_tag(api, col, " [removable]");
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    struct tat_drive_info drives[16];
    int count;
    int i;

    (void)argc;
    (void)argv;
    count = api->drive_list(drives, 16);
    if (count < 0) {
        api->print("drivescan: drive list is unavailable\n");
        return 1;
    }
    print_padded(api, "DEV", COL_LETTER);
    print_padded(api, "TYPE", COL_TYPE);
    print_padded(api, "LABEL", COL_LABEL);
    api->print("CAPACITY\n");
    for (i = 0; i < count; i++) {
        struct tat_drive_info *d = &drives[i];
        char letter = d->letter;
        char letter_col[4];
        unsigned int col;
        if (letter >= 'a' && letter <= 'z')
            letter = (char)(letter - 'a' + 'A');
        letter_col[0] = letter;
        letter_col[1] = ':';
        letter_col[2] = '\0';
        col = print_padded(api, letter_col, COL_LETTER);
        col += print_padded(api, d->kind[0] ? d->kind : "Storage", COL_TYPE);
        col += print_padded(api, d->label[0] ? d->label : "UNTITLED", COL_LABEL);
        if (!d->sectors) {
            api->print("capacity unavailable");
            col += 20u;
        } else {
            col += print_sectors(api, d->sectors);
        }
        print_status_tags(api, &col, d->flags);
        api->putchar('\n');
    }
    if (count == 0)
        api->print("(no drives found)\n");
    return 0;
}
