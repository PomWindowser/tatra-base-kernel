/*
 * help.tat - Command overview for the shell.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    api->print(
        "Tatra Base Kernel 0.1.0 - shell commands:\n"
        "  help             this list\n"
        "  ls [-h] [-nh] [path]  list files; ls -a sets the persistent filter\n"
        "  cd <path>        change directory (.. and / supported)\n"
        "  i                system identity, ring, task, uptime\n"
        "  mkdir <name> [-h]  create a folder, -h hides it\n"
        "  mdir <name> -h|-nh  set or clear the hidden bit\n"
        "  rm <name> [-f]   remove an entry; rm -a [-h|-nh] cleans folders\n"
        "  nohideplease     unlock hidden folders in this shell\n"
        "  yeshideplease    lock hidden folders again\n"
        "  mem              heap and firmware memory report\n"
        "  tasks            show scheduler tasks and kernel rings\n"
        "  hello <path>     start a TAT1 binary as a background ring 0 task\n"
        "  bye <taskname> [-f]  stop a task; -f forces protected targets\n"
        "  say <text...>    echo text\n"
        "  mode             system mode, version, cores, uptime\n"
        "  res [list|WxH]   show display modes or switch 32bpp VBE mode\n"
        "  color <mode>     set color mode (normal|monochrome|16|amber|green)\n"
        "  drivertest       check the loaded tbdg.to header\n"
        "  displaytest      four-stage visual display test\n"
        "  time             print the RTC date and time\n"
        "  time -s HH:MM:SS | time -s YYYY-MM-DD HH:MM:SS   set the RTC\n"
        "  recovery         set the CMOS flag and reboot into recovery menu\n"
        "  panic            recoverable panic demo (R/Enter returns)\n"
        "  reboot           reboot\n"
        "  shutdown         power off\n"
        "\nAlt+F1 returns to the recovery menu from the recovery shell.\n"
        "C:/boot and C:/rf are hidden system folders.\n");
    return 0;
}
