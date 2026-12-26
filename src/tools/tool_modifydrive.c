/*
 * modifydrive.tat - Publish, hide or wipe a FAT32 drive.
 *
 * Usage:
 *   modifydrive <DRIVE> -nh    unhide and unlock the volume
 *   modifydrive <DRIVE> -h     hide and lock the volume
 *   modifydrive <DRIVE> -w     wipe the FAT32 volume after typed confirmation
 *
 * Critical and system volumes (C:, R:, and the recovery mirror) need
 * administrator or sudo authority. A hidden or locked volume, including R: in
 * its default state, is refused by the kernel wipe path until it has been
 * published with -nh, so a mistyped wipe command cannot erase the recovery
 * copy by accident.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

static void usage(struct tat_api *api)
{
    api->print("usage: modifydrive <DRIVE> -nh | -h | -w\n");
    api->print("  -nh  unhide and unlock a volume (for example: modifydrive R:/ -nh)\n");
    api->print("  -h   hide and lock a volume\n");
    api->print("  -w   wipe a FAT32 volume; needs typed confirmation and sudo for system drives\n");
}

static char parse_letter(const char *text)
{
    char c;
    if (!text || !text[0])
        return 0;
    c = text[0];
    if (c >= 'a' && c <= 'z')
        c = (char)(c - 'a' + 'A');
    if (c < 'A' || c > 'Z')
        return 0;
    if (text[1] == '\0')
        return c;
    if (text[1] == ':' && (text[2] == '\0' ||
                           (text[2] == '/' && text[3] == '\0')))
        return c;
    return 0;
}

static int confirm_wipe(struct tat_api *api, char letter)
{
    char answer[32];
    api->print("\nWARNING: modifydrive -w erases every file and folder on ");
    api->putchar(letter);
    api->print(":.\n");
    api->print("This cannot be undone. System and recovery drives also need sudo.\n");
    api->print("Type WIPE to confirm, anything else cancels: ");
    if (t_read_line(api, answer, sizeof(answer), 0) < 0)
        return 0;
    return t_streq(answer, "WIPE");
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    char letter;
    char letter_arg[2];
    const char *option;
    int op;
    int rc;

    if (argc == 2 && argv[1] && t_streq(argv[1], "-h")) {
        usage(api);
        return 0;
    }
    if (argc != 3) {
        usage(api);
        return 1;
    }
    letter = parse_letter(argv[1]);
    if (!letter) {
        api->print("modifydrive: expected a drive letter such as C:, H: or R:/\n");
        return 1;
    }
    option = argv[2];
    if (t_streq(option, "-nh"))
        op = TAT_DRIVE_UNHIDE;
    else if (t_streq(option, "-h"))
        op = TAT_DRIVE_HIDE;
    else if (t_streq(option, "-w"))
        op = TAT_DRIVE_WIPE;
    else {
        usage(api);
        return 1;
    }

    if (op == TAT_DRIVE_WIPE && !confirm_wipe(api, letter)) {
        api->print("wipe cancelled\n");
        return 1;
    }

    letter_arg[0] = letter;
    letter_arg[1] = '\0';
    rc = api->drive_modify(letter_arg, op, op == TAT_DRIVE_WIPE ? "WIPE" : "");
    if (rc == 0) {
        api->putchar(letter);
        api->print(": ");
        if (op == TAT_DRIVE_UNHIDE)
            api->print("unhidden and unlocked\n");
        else if (op == TAT_DRIVE_HIDE)
            api->print("hidden and locked\n");
        else
            api->print("wiped and reformatted\n");
        return 0;
    }
    if (rc == -2) {
        api->print("sudo required: run `sudo modifydrive ");
        api->putchar(letter);
        api->print(": ");
        api->print(option);
        api->print("`\n");
        return 1;
    }
    if (op == TAT_DRIVE_WIPE) {
        api->print("modifydrive: cannot wipe ");
        api->putchar(letter);
        api->print(": (hidden or locked volumes must be unhidden with -nh first; removable media cannot be wiped)\n");
    } else {
        api->print("modifydrive: no such drive: ");
        api->putchar(letter);
        api->print(":\n");
    }
    return 1;
}
