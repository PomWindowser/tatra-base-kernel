/*
 * deluser.tat - Old name for userdel.
 *
 * Kept as a separate file so the shell finds it like any other tool. The delete
 * itself goes through userdel, including its sudo check and the rule that the
 * last administrator stays.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    return t_forward(api, "userdel", argc, argv);
}
