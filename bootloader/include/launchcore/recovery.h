#pragma once

#include <stddef.h>
#include <stdint.h>

typedef enum {
    LAUNCHCORE_RECOVERY_OK = 0,
    LAUNCHCORE_RECOVERY_ERR_COMMAND,
    LAUNCHCORE_RECOVERY_ERR_ARG,
    LAUNCHCORE_RECOVERY_ERR_STORAGE,
    LAUNCHCORE_RECOVERY_ERR_BAD_STATE,
    LAUNCHCORE_RECOVERY_ERR_BAD_IMAGE,
    LAUNCHCORE_RECOVERY_ERR_NO_SPACE,
    /* Signature missing, invalid, by an unknown key, or present on a no-sign
     * bootloader (7). */
    LAUNCHCORE_RECOVERY_ERR_SIGNATURE,
    /* A provisioning record older than (or as old as, but different from) the
     * stored one (8). */
    LAUNCHCORE_RECOVERY_ERR_ROLLBACK,
    /* A provisioning record bound to another device (9). */
    LAUNCHCORE_RECOVERY_ERR_DEVICE,
} launchcore_recovery_status_t;

launchcore_recovery_status_t launchcore_recovery_handle_command(const char *command, char *response, size_t response_len);
launchcore_recovery_status_t launchcore_recovery_install_begin(uint32_t image_size);
launchcore_recovery_status_t launchcore_recovery_install_write(const void *data, size_t len);
launchcore_recovery_status_t launchcore_recovery_install_finish(void);
launchcore_recovery_status_t launchcore_recovery_install_abort(void);
/* The board's recovery transport loop (LCRP, or a board override). Without
 * one it returns at once. */
void launchcore_recovery_run(void);
/* Where the bootloader stays after launchcore_recovery_run() returns: never
 * returns on target (feeds the watchdog, calls platform_recovery_idle()).
 * Weak; host builds return. docs/recovery_protocol.md. */
void launchcore_recovery_hold(void);
