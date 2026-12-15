/*
 * recovery.tat - Ask the next boot to open the recovery menu.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

static void cmos_write(unsigned char reg, unsigned char value)
{
    __asm__ volatile("outb %0, %1"
                     :
                     : "a"(reg), "Nd"((unsigned short)0x70));
    __asm__ volatile("outb %0, %1"
                     :
                     : "a"(value), "Nd"((unsigned short)0x71));
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;

    /* NVRAM byte 0x34; the kernel reads and clears it at boot. */
    cmos_write(0x34, 0x52);
    api->print("recovery flag set; rebooting into recovery menu...\n");
    api->reboot();
    api->print("recovery: reboot did not happen\n");
    return 1;
}
