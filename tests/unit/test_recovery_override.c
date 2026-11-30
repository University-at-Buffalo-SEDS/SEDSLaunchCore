/*
 * A board that keeps its own launchcore_recovery_run() and
 * launchcore_recovery_handle_command() (as the H7 prototype does) still links
 * against a launchcore_core that contains recovery.c.
 */
#include "launchcore/recovery.h"
#include <assert.h>
#include <string.h>

static int board_runs;

launchcore_recovery_status_t launchcore_recovery_handle_command(const char *command, char *response,
    size_t response_len)
{
    (void)command;
    strncpy(response, "OK BOARD", response_len);
    response[response_len - 1u] = '\0';
    return LAUNCHCORE_RECOVERY_OK;
}

void launchcore_recovery_run(void)
{
    ++board_runs;
}

int main(void)
{
    char response[32];
    assert(launchcore_recovery_handle_command("HELLO", response, sizeof(response)) == LAUNCHCORE_RECOVERY_OK);
    assert(strcmp(response, "OK BOARD") == 0);
    launchcore_recovery_run();
    assert(board_runs == 1);
    return 0;
}
