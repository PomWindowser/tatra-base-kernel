/*
 * delete.tat - Short name for userdel.
 *
 * Removing an account is the same operation whichever word the user typed, so
 * this tool forwards to userdel instead of repeating the checks.
 *
 * Author: PomWindowser, 2026
 */

#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    return t_forward(api, "userdel", argc, argv);
}
