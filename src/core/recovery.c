/*
 * recovery.c - Boot integrity gate, ten-second warning and the recovery menu.
 *
 * Runs after the VFS and display driver are up. Auto repair only copies from
 * C:/rf; if the mirror is also damaged it reports the failure and leaves the
 * rest of the tree alone.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

#define CELL_W 12
#define CELL_H 16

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

    console_set_color(0x00D8E0E8u, 0x00000000u);
    console_clear();
    console_puts("Auto repair: restoring C:/ from C:/rf ...\n");
    result = vfs_auto_repair();
    if (result == 0) {
        console_puts("Repair complete. Rebooting into the normal kernel.\n");
        log_msg("OK", "auto repair restored the system tree; rebooting");
        timer_wait_ms(1200);
        power_reboot();
    }
    console_puts("Repair could not restore every required entry.\n");
    console_puts("The recovery mirror is damaged too; nothing else was changed.\n");
    log_msg("ERROR", "auto repair failed; C:/rf is incomplete");
    console_puts("\nPress any key to return to the menu.\n");
    kbd_wait();
}

static void boot_warning(void)
{
    int remaining;
    int pressed_enter = 0;

    console_set_color(0x00FFFFFFu, 0x00500000u);
    console_clear();
    console_puts("Recovery menu in 10 seconds - press Enter to shutdown\n");
    serial_puts("Recovery menu in 10 seconds - press Enter to shutdown\n");
    for (remaining = 10; remaining > 0 && !pressed_enter; remaining--) {
        int slice;
        console_gotoxy(0, 2);
        console_printf("Countdown: %d seconds   ", remaining);
        for (slice = 0; slice < 100; slice++) {
            int key;
            timer_wait_ms(10);
            key = kbd_get();
            if (key == '\n' || key == '\r') {
                pressed_enter = 1;
                break;
            }
        }
    }
    if (pressed_enter) {
        console_set_color(0x00D8E0E8u, 0x00000000u);
        console_clear();
        power_shutdown();
    }
}

#define CMOS_RECOVERY_REG   0x34u
#define CMOS_RECOVERY_MAGIC 0x52u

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

void boot_integrity_gate(void)
{
    char bad[96];
    int selected = 0;
    const char *note = 0;
    int optional_missing;
    int forced;
    int integrity_ok;

    forced = take_recovery_request();

    /* Check optional tools first and log warnings */
    optional_missing = vfs_check_optional_tools();
    if (optional_missing > 0)
        log_msg("WARN", "%u optional tools missing, continuing boot", optional_missing);

    integrity_ok = vfs_integrity_check(bad, sizeof(bad)) == 0;
    if (integrity_ok)
        log_msg("OK", "boot integrity check passed (%u vfs nodes)", vfs_node_count());
    else
        log_msg("ERROR", "boot integrity check failed at %s", bad);

    if (forced) {
        log_msg("WARN", "recovery boot requested; opening recovery menu");
        note = "Recovery boot requested from the shell.";
    } else {
        if (integrity_ok)
            return;
        boot_warning();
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
                vfs_set_recovery(1);
                vfs_set_hidden_unlocked(1);
                console_set_color(0x00D8E0E8u, 0x00000000u);
                console_clear();
                shell_recovery();
                vfs_set_hidden_unlocked(0);
                vfs_set_recovery(0);
                note = "Returned from the recovery shell.";
            } else if (selected == 2) {
                if (integrity_ok)
                    log_msg("OK", "user chose Try To Boot");
                else
                    log_msg("WARN", "user chose Try To Boot despite %s", bad);
                console_set_color(0x00D8E0E8u, 0x00000000u);
                console_clear();
                return;
            } else {
                power_shutdown();
            }
        }
    }
}
