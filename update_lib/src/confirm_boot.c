#include "launchcore/config.h"
#include "launchcore/metadata.h"
#include "launchcore/update.h"
#if LAUNCHCORE_BOOTLOADER_COPIES
#include "launchcore/bootloader_copies.h"
#endif

static launchcore_status_t confirm_application(launchcore_metadata_t *record)
{
    launchcore_metadata_t md = *record;
    /* Confirm the image that is actually executing. active_slot only records
     * the last confirmed slot, so it must not override a pending image the
     * bootloader has started, and a finished update that has not booted yet
     * must neither be confirmed nor cancelled by the running image. */
    launchcore_slot_id_t active = launchcore_metadata_running_slot(&md);
    if (!launchcore_slot_id_is_valid(active)) return LAUNCHCORE_ERR_BAD_STATE;
    bool on_trial = md.pending_slot == (uint8_t)active;
    if (!on_trial && md.confirmed_slot == (uint8_t)active && md.active_slot == (uint8_t)active &&
        launchcore_metadata_slot_state(&md, active) == LAUNCHCORE_SLOT_CONFIRMED) {
        return LAUNCHCORE_OK;
    }
    launchcore_slot_id_t old = (launchcore_slot_id_t)md.confirmed_slot;
    if (launchcore_slot_id_is_valid(old) && old != active) {
        launchcore_metadata_set_slot_state(&md, old, LAUNCHCORE_SLOT_VALID_ROLLBACK);
    }
    launchcore_metadata_set_slot_state(&md, active, LAUNCHCORE_SLOT_CONFIRMED);
    md.active_slot = (uint8_t)active;
    md.confirmed_slot = (uint8_t)active;
    if (on_trial) {
        md.pending_slot = LAUNCHCORE_SLOT_NONE;
        md.boot_attempts = 0u;
    }
    if (md.update_kind == LAUNCHCORE_UPDATE_KIND_APPLICATION &&
        md.update_result == LAUNCHCORE_UPDATE_RESULT_VALIDATED) {
        md.update_result = LAUNCHCORE_UPDATE_RESULT_SUCCESS;
        md.update_reason = LAUNCHCORE_UPDATE_REASON_NONE;
    }
    if (launchcore_metadata_commit(&md) != LAUNCHCORE_METADATA_OK) return LAUNCHCORE_ERR_METADATA;
    return LAUNCHCORE_OK;
}

launchcore_status_t launchcore_confirm_boot(void)
{
    launchcore_metadata_t md;
    (void)launchcore_metadata_read_latest(&md);
#if LAUNCHCORE_BOOTLOADER_COPIES
    /* An application that runs well also proves the bootloader under it. */
    const bool bootloader_kept = launchcore_bootloader_confirm();
    if (bootloader_kept && md.update_kind == LAUNCHCORE_UPDATE_KIND_BOOTLOADER &&
        md.update_result == LAUNCHCORE_UPDATE_RESULT_VALIDATED) {
        md.update_result = LAUNCHCORE_UPDATE_RESULT_SUCCESS;
        if (launchcore_metadata_commit(&md) != LAUNCHCORE_METADATA_OK) return LAUNCHCORE_ERR_METADATA;
    }
#endif
    launchcore_status_t status = confirm_application(&md);
#if LAUNCHCORE_BOOTLOADER_COPIES
    if (status == LAUNCHCORE_OK && !bootloader_kept) status = LAUNCHCORE_ERR_FLASH;
#endif
    return status;
}

launchcore_status_t launchcore_request_recovery(void)
{
    launchcore_metadata_t md;
    (void)launchcore_metadata_read_latest(&md);
    md.flags |= LAUNCHCORE_METADATA_FLAG_RECOVERY_REQUESTED;
    return launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK ? LAUNCHCORE_OK : LAUNCHCORE_ERR_METADATA;
}
