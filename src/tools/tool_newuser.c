/*
 * newuser.tat - Old name for useradd.
 *
 * The account commands were documented as useradd/newuser and
 * userdel/deluser/delete, so each spelling is shipped as its own file and the
 * shell resolves all of them. This tool forwards to useradd.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    return t_forward(api, "useradd", argc, argv);
}
