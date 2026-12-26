/*
 * recovery.c - Boot integrity gate, ten-second warning and the recovery menu.
 *
 * Runs after the VFS and display driver are up. A missing or damaged file on
 * C: or on the R: mirror, or a request left in CMOS by recovery.tat, opens the
 * recovery menu. Auto repair restores C: from R: and immediately reboots into
 * the normal kernel; the shell entry publishes R: and every hidden folder for
 * the duration of the session and Alt+F1 returns to the menu.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

#define CELL_W 12
#define CELL_H 16

#define RECOVERY_FILE       boot_config_recovery_path()
#define RECOVERY_MAGIC      "TATREC1"
#define RECOVERY_VERSION    1u
#define RECOVERY_HEADER_LEN 24u
#define RECOVERY_FILE_MAX   (64u * 1024u)

static u32 rec_le32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
           ((u32)p[3] << 24);
}

/* The recovery menu is driven by the real R:/recovery.tat on disk. Validate
 * its header, size and CRCs before trusting it so a missing or truncated file
 * can never crash the kernel or silently fall back to a baked-in payload. */
static int recovery_file_status(char *reason, u32 cap)
{
    struct vnode *node;
    u8 *data;
    u32 size;
    u32 payload_size;
    u32 payload_crc;
    int got;
    int status = -1;
    int saved_internal;

    if (reason && cap)
        reason[0] = '\0';
    saved_internal = vfs_internal_mode();
    vfs_set_internal(1);
    node = vfs_lookup(RECOVERY_FILE);
    if (!node) {
        if (reason && cap)
            ksnprintf(reason, cap,
                      "no recovery file present on disk (%s is missing)",
                      RECOVERY_FILE);
        status = -1;
        goto out;
    }
    if (vfs_node_is_dir(node)) {
        if (reason && cap)
            ksnprintf(reason, cap, "%s is not a file", RECOVERY_FILE);
        status = -2;
        goto out;
    }
    size = vfs_file_size(RECOVERY_FILE);
    if (size < RECOVERY_HEADER_LEN || size > RECOVERY_FILE_MAX) {
        if (reason && cap)
            ksnprintf(reason, cap, "%s has an invalid size (%u bytes)",
                      RECOVERY_FILE, size);
        status = -2;
        goto out;
    }
    data = (u8 *)heap_alloc(size, 4);
    if (!data) {
        if (reason && cap)
            ksnprintf(reason, cap, "not enough memory to read %s", RECOVERY_FILE);
        status = -2;
        goto out;
    }
    got = vfs_read_at(RECOVERY_FILE, 0, data, size);
    if (got != (int)size) {
        if (reason && cap)
            ksnprintf(reason, cap, "%s could not be read", RECOVERY_FILE);
        status = -2;
    } else if (kstrncmp((const char *)data, RECOVERY_MAGIC, 7) != 0 ||
               data[7] != '\0') {
        if (reason && cap)
            ksnprintf(reason, cap, "%s header magic is invalid", RECOVERY_FILE);
        status = -2;
    } else if (rec_le32(data + 8) != RECOVERY_VERSION) {
        if (reason && cap)
            ksnprintf(reason, cap, "%s header version is unsupported",
                      RECOVERY_FILE);
        status = -2;
    } else if (rec_le32(data + 12) != size - RECOVERY_HEADER_LEN) {
        if (reason && cap)
            ksnprintf(reason, cap, "%s payload size does not match the file",
                      RECOVERY_FILE);
        status = -2;
    } else if (rec_le32(data + 20) != kcrc32(data, 20)) {
        if (reason && cap)
            ksnprintf(reason, cap, "%s header checksum mismatch", RECOVERY_FILE);
        status = -2;
    } else {
        payload_size = rec_le32(data + 12);
        payload_crc = rec_le32(data + 16);
        if (kcrc32(data + RECOVERY_HEADER_LEN, payload_size) != payload_crc) {
            if (reason && cap)
                ksnprintf(reason, cap, "%s payload checksum mismatch",
                          RECOVERY_FILE);
            status = -2;
        } else {
            status = 0;
        }
    }
    heap_free(data);
out:
    vfs_set_internal(saved_internal);
    return status;
}

static int recovery_file_usable(char *reason, u32 cap)
{
    int rc = recovery_file_status(reason, cap);
    if (rc == 0)
        return 1;
    if (reason && cap && !reason[0])
        ksnprintf(reason, cap, "no usable recovery file present on disk");
    return 0;
}

static void box(int x, int y, int w, int h, const char *title)
{
    int i;
    if (x < 0 || y < 0 || w < 2 || h < 2)
        return;
    console_set_color(0x00C8E0F0u, 0x00000000u);
    for (i = 0; i < w; i++) {
        console_gotoxy(x + i, y);
        console_putc(i == 0 ? '+' : (i == w - 1 ? '+' : '-'));
        console_gotoxy(x + i, y + h - 1);
        console_putc(i == 0 ? '+' : (i == w - 1 ? '+' : '-'));
    }
    for (i = 0; i < h; i++) {
        console_gotoxy(x, y + i);
        console_putc('|');
        console_gotoxy(x + w - 1, y + i);
        console_putc('|');
    }
    if (title) {
        console_gotoxy(x + 2, y);
        console_printf(" %s ", title);
    }
}

static void recovery_menu(int selected, const char *note)
{
    const char *options[] = {
        "Auto repair",
        "Shell",
        "Try To Boot",
        "Shutdown",
    };
    int cols = console_cols();
    int rows = console_rows();
    int w = 56;
    int h = 14;
    int x;
    int y;
    int i;

    if (w > cols)
        w = cols;
    if (h > rows)
        h = rows;
    x = (cols - w) / 2;
    y = (rows - h) / 2;
    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;
    console_set_color(0x00D8E0E8u, 0x00000000u);
    console_clear();
    box(x, y, w, h, "RECOVERY CONSOLE");
    if (w > 4) {
        console_gotoxy(x + 2, y + 2);
        console_printf("The system tree is incomplete.");
    }
    for (i = 0; i < 4; i++) {
        if (y + 5 + i >= rows)
            break;
        console_gotoxy(x + 3, y + 5 + i);
        if (i == selected) {
            console_set_color(0x00000000u, 0x00A8C8D8u);
            if (w > 4 && x + 2 < cols)
                console_fill((x + 2) * CELL_W, (y + 5 + i) * CELL_H,
                             (w - 4) * CELL_W, CELL_H, 0x00A8C8D8u);
            console_gotoxy(x + 3, y + 5 + i);
            console_printf("%s", options[i]);
            int pad = (w - 6) - (int)kstrlen(options[i]);
            while (pad-- > 0)
                console_putc(' ');
            console_set_color(0x00D8E0E8u, 0x00000000u);
        } else {
            console_printf("%s", options[i]);
        }
    }
    if (y + h >= 3 && y + h - 3 < rows) {
        console_gotoxy(x + 2, y + h - 3);
        console_printf("Up/Down, Enter to select.");
    }
    if (note && y + h + 1 < rows) {
        console_gotoxy(0, y + h + 1);
        console_printf("%s", note);
    }
}

static void auto_repair_screen(void)
{
    int result;
    char reason[96];

    console_set_color(0x00D8E0E8u, 0x00000000u);
    console_clear();
    if (!recovery_file_usable(reason, sizeof(reason))) {
        console_printf("Recovery unavailable: %s\n", reason);
        log_msg("WARN", "auto repair skipped: %s", reason);
        console_puts("\nPress any key to return to the menu.\n");
        kbd_wait();
        return;
    }
    console_puts("Auto repair: restoring C:/ from R:/ ...\n");
    result = vfs_auto_repair();
    if (result == 0) {
        console_puts("Repair complete. Rebooting into the normal kernel.\n");
        log_msg("OK", "auto repair restored the system tree; rebooting");
        timer_wait_ms(1200);
        power_reboot();
    }
    console_puts("Repair could not restore every required entry.\n");
    console_puts("The R:/ recovery mirror is damaged too; nothing else was changed.\n");
    log_msg("ERROR", "auto repair failed; the R:/ mirror is incomplete");
    console_puts("\nPress any key to return to the menu.\n");
    kbd_wait();
}

static int missing_line(const char *missing, int index, char *out, u32 cap)
{
    const char *p = missing;
    int line = 0;
    u32 n = 0;

    if (!missing || !out || !cap)
        return 0;
    out[0] = '\0';
    while (*p) {
        const char *start = p;
        while (*p && *p != '\n')
            p++;
        if (line == index) {
            while (start < p && *start == ' ')
                start++;
            while (start < p && n + 1u < cap)
                out[n++] = *start++;
            out[n] = '\0';
            return 1;
        }
        if (*p == '\n')
            p++;
        line++;
    }
    return 0;
}

static int ask_recovery(const char *missing, int missing_count)
{
    char line[64];
    char item[48];
    int cols = console_cols();
    int rows = console_rows();
    int available;
    int columns = 1;
    int cell_w;
    int item_rows;
    int prompt_row;
    int i;

    console_set_color(0x00FFFFFFu, 0x00500000u);
    console_clear();
    console_puts("The system tree is incomplete.\n\n");
    ksnprintf(line, sizeof(line), "Missing items (%d):\n", missing_count);
    console_puts(line);

    serial_puts("Missing items:\n");
    if (missing)
        serial_puts(missing);
    serial_puts("Do you want to go to recovery? [ENTER - Yes | ESC - Shutdown]\n");

    available = rows - 5;
    if (available < 1)
        available = 1;
    while (missing_count > columns * available && columns < 3)
        columns++;
    cell_w = cols > 0 ? cols / columns : 80;
    if (cell_w < 1)
        cell_w = 1;

    for (i = 0; i < missing_count; i++) {
        int row = i / columns;
        int col = i % columns;
        if (!missing_line(missing, i, item, sizeof(item)))
            continue;
        console_gotoxy(col * cell_w + 2, 3 + row);
        console_printf("%s", item);
    }

    item_rows = (missing_count + columns - 1) / columns;
    if (item_rows < 1)
        item_rows = 1;
    prompt_row = 3 + item_rows + 1;
    if (prompt_row < rows)
        console_gotoxy(0, prompt_row);
    else
        console_gotoxy(0, rows > 0 ? rows - 1 : 0);
    console_puts("Do you want to go to recovery? [ENTER - Yes | ESC - Shutdown]\n");

    for (;;) {
        int key = kbd_wait();
        if (key == '\n' || key == '\r')
            return 1;
        if (key == KEY_ESC)
            return 0;
    }
}

static void recovery_countdown(void)
{
    int remaining;
    int num_x;
    int num_y;
    int slice;

    console_set_color(0x00FFFFFFu, 0x00500000u);
    console_clear();
    console_puts("Recovery mode starting in ");
    num_x = console_cursor_x();
    num_y = console_cursor_y();
    console_puts("10");
    console_puts(" seconds\n");
    console_puts("ENTER - continue now | ESC - shutdown\n");
    serial_puts("Recovery mode starting in 10 seconds - ENTER to continue, ESC to shutdown\n");

    for (remaining = 10; remaining > 0; remaining--) {
        console_gotoxy(num_x, num_y);
        console_printf("%2d", remaining);
        for (slice = 0; slice < 100; slice++) {
            int key;
            timer_wait_ms(10);
            key = kbd_get();
            if (key == '\n' || key == '\r')
                return;
            if (key == KEY_ESC)
                power_shutdown();
        }
    }
    console_gotoxy(0, num_y + 2);
    console_puts("\n");
}

#define CMOS_RECOVERY_REG   0x34u
#define CMOS_RECOVERY_MAGIC 0x52u

/* The recovery shell is a Ring 3 task. The boot gate records the request and
 * returns so kmain can start the scheduler; shell code never runs in Ring 0. */
static int recovery_shell_pending;

int recovery_shell_take_pending(void)
{
    int value = recovery_shell_pending;
    recovery_shell_pending = 0;
    return value;
}

#define CMOS_TRY_BOOT_REG   0x35u
#define CMOS_TRY_BOOT_MAGIC 0x54u

static void request_try_boot(void)
{
    outb(0x70, CMOS_TRY_BOOT_REG);
    outb(0x71, CMOS_TRY_BOOT_MAGIC);
}

static int take_try_boot_request(void)
{
    u8 value;

    outb(0x70, CMOS_TRY_BOOT_REG);
    value = inb(0x71);
    if (value != CMOS_TRY_BOOT_MAGIC)
        return 0;
    outb(0x70, CMOS_TRY_BOOT_REG);
    outb(0x71, 0);
    return 1;
}

/* Called from the Ring 3 recovery shell through a syscall when Alt+F1 asks to
 * leave it. Returns 0 when Shell is chosen again, 1 when Try To Boot clears
 * recovery mode and lets the shell continue as the normal Ring 3 shell. */
int recovery_shell_menu(void)
{
    int selected = 0;
    const char *note = "Returned from the recovery shell.";
    char reason[96];

    if (!recovery_file_usable(reason, sizeof(reason))) {
        console_set_color(0x00FFFFFFu, 0x00500000u);
        console_clear();
        console_printf("Recovery unavailable: %s\n", reason);
        log_msg("WARN", "recovery shell left: %s", reason);
        console_puts("Leaving recovery mode.\n");
        vfs_set_hidden_unlocked(0);
        vfs_set_recovery(0);
        return 1;
    }

    for (;;) {
        int key;
        recovery_menu(selected, note);
        key = kbd_wait();
        if (key == KEY_UP) {
            selected = (selected + 3) % 4;
        } else if (key == KEY_DOWN) {
            selected = (selected + 1) % 4;
        } else if (key == '\n' || key == '\r') {
            if (selected == 0) {
                auto_repair_screen();
                note = 0;
            } else if (selected == 1) {
                return 0;
            } else if (selected == 2) {
                log_msg("OK", "Try To Boot: restarting the disk boot path");
                request_try_boot();
                power_reboot();
            } else {
                power_shutdown();
            }
        }
    }
}

static int take_recovery_request(void)
{
    u8 value;

    outb(0x70, CMOS_RECOVERY_REG);
    value = inb(0x71);
    if (value != CMOS_RECOVERY_MAGIC)
        return 0;
    outb(0x70, CMOS_RECOVERY_REG);
    outb(0x71, 0);
    return 1;
}

static int missing_count_drive(const char *missing, char drive)
{
    /* Counts one drive's entries in the missing-file text list. */
    const char *p = missing;
    int count = 0;

    while (p && *p) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (p[0] == drive && p[1] == ':' && p[2] == '/')
            count++;
        while (*p && *p != '\n')
            p++;
        if (*p == '\n')
            p++;
    }
    return count;
}

static int recovery_mirrors_missing(void)
{
    return !vfs_manifest_present('R');
}

void boot_integrity_gate(void)
{
    char missing[1024];
    char recovery_reason[96];
    int missing_count;
    int live_missing_count;
    int mirror_missing_count;
    int selected = 0;
    const char *note = 0;
    int optional_missing;
    int forced;
    int try_boot;
    int integrity_ok;
    int mirrors_missing;
    int recovery_ok;

    forced = take_recovery_request();
    try_boot = take_try_boot_request();
    if (try_boot) {
        if (boot_info_get()->recovery_boot) {
            log_msg("WARN", "Try To Boot ignored: running the R: recovery kernel");
        } else if (!forced) {
            log_msg("OK", "Try To Boot: continuing the disk boot without recovery");
            return;
        }
    }
    recovery_ok = recovery_file_usable(recovery_reason, sizeof(recovery_reason));
    if (!recovery_ok) {
        console_printf("Recovery unavailable: %s\n", recovery_reason);
        log_msg("WARN", "recovery unavailable: %s", recovery_reason);
    }

    /* Check optional tools first and log warnings */
    optional_missing = vfs_check_optional_tools();
    if (optional_missing > 0)
        log_msg("WARN", "%u optional tools missing, continuing boot", optional_missing);

    missing_count = vfs_collect_missing(missing, sizeof(missing));
    live_missing_count = missing_count_drive(missing, 'C');
    mirror_missing_count = missing_count_drive(missing, 'R');
    missing_count = live_missing_count + mirror_missing_count;
    mirrors_missing = recovery_mirrors_missing() || mirror_missing_count > 0;
    integrity_ok = live_missing_count == 0;

    if (integrity_ok)
        log_msg("OK", "boot integrity check passed (%u vfs nodes)", vfs_node_count());
    else
        log_msg("ERROR", "boot integrity check failed: %d required entries missing",
                live_missing_count);

    /* A damaged mirror must not strand a healthy live system. The disk-backed
     * recovery file is checked separately, so a forced request is only acted
     * on when the gate on R: is actually usable. */
    if (mirrors_missing && integrity_ok) {
        console_puts("Recovery Mirrors Are Missing\n");
        console_puts("Restore the recovery mirrors to make them available next time.\n");
    }
    if (!recovery_ok) {
        if (forced)
            log_msg("WARN", "recovery request ignored; no valid recovery file on disk");
        if (!integrity_ok) {
            log_msg("ERROR", "system incomplete but recovery cannot run without %s",
                    RECOVERY_FILE);
            console_puts("Recovery will not start without a valid recovery file on disk.\n");
        } else if (forced) {
            console_puts("Recovery will not start without a valid recovery file on disk.\n");
        }
        return;
    }

    if (!integrity_ok) {
        if (forced) {
            log_msg("WARN", "recovery boot requested; opening recovery menu");
            note = "Recovery boot requested from the shell.";
        }
        if (!ask_recovery(missing, missing_count))
            power_shutdown();
        recovery_countdown();
        console_set_color(0x00D8E0E8u, 0x00000000u);
    } else if (!forced) {
        return;
    } else {
        log_msg("WARN", "recovery boot requested; opening recovery menu");
        note = "Recovery boot requested from the shell.";
    }

    for (;;) {
        recovery_menu(selected, note);
        int key = kbd_wait();
        if (key == KEY_UP)
            selected = (selected + 3) % 4;
        else if (key == KEY_DOWN)
            selected = (selected + 1) % 4;
        else if (key == '\n' || key == '\r') {
            if (selected == 0) {
                auto_repair_screen();
                note = 0;
            } else if (selected == 1) {
                /* The recovery shell runs as a Ring 3 task started by kmain.
                 * It reaches R: and every hidden folder for this session;
                 * Alt+F1 inside it returns to this menu through a syscall. */
                vfs_set_internal(0);
                vfs_set_recovery(1);
                vfs_set_hidden_unlocked(1);
                console_set_color(0x00D8E0E8u, 0x00000000u);
                console_clear();
                recovery_shell_pending = 1;
                return;
            } else if (selected == 2) {
                if (integrity_ok)
                    log_msg("OK", "Try To Boot: restarting the disk boot path");
                else
                    log_msg("WARN", "Try To Boot: restarting the disk boot path despite %d missing entries",
                            missing_count);
                request_try_boot();
                power_reboot();
            } else {
                power_shutdown();
            }
        }
    }
}
