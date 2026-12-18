#include "launchcore/boot.h"
#include "launchcore/bundle.h"
#include "launchcore/config.h"
#include "launchcore/delta.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/platform.h"
#include "launchcore/recovery.h"
#include "launchcore/storage.h"
#include "launchcore/update_status.h"
#include <stddef.h>
#include <string.h>
#if LAUNCHCORE_BOOT_INFO_ENABLE
#include "launchcore/boot_info.h"
#endif
#if LAUNCHCORE_THERMAL
#include "launchcore/thermal.h"
#define THERMAL_POLL() launchcore_thermal_boot_poll()
#else
#define THERMAL_POLL() ((void)0)
#endif

static bool reject_pending(launchcore_metadata_t *md, launchcore_slot_id_t slot,
    launchcore_update_reason_t reason)
{
    launchcore_metadata_set_slot_state(md, slot, LAUNCHCORE_SLOT_BAD);
    if (reason == LAUNCHCORE_UPDATE_REASON_NOT_CONFIRMED) {
        md->flags |= LAUNCHCORE_METADATA_FLAG_TRIAL_FAILED(slot);
    } else {
        md->flags &= ~LAUNCHCORE_METADATA_FLAG_TRIAL_FAILED(slot);
    }
    md->pending_slot = LAUNCHCORE_SLOT_NONE;
    md->boot_attempts = 0u;
    md->update_kind = LAUNCHCORE_UPDATE_KIND_APPLICATION;
    md->update_attempted = 1u;
    md->update_result = LAUNCHCORE_UPDATE_RESULT_FAILED;
    md->update_reason = (uint8_t)reason;
    return launchcore_metadata_commit(md) == LAUNCHCORE_METADATA_OK;
}

#if LAUNCHCORE_VERIFY_AT_BOOT
static bool reject_slot(launchcore_metadata_t *md, launchcore_slot_id_t slot,
    launchcore_update_reason_t reason)
{
    launchcore_metadata_set_slot_state(md, slot, LAUNCHCORE_SLOT_BAD);
    md->flags &= ~LAUNCHCORE_METADATA_FLAG_TRIAL_FAILED(slot);
    md->update_kind = LAUNCHCORE_UPDATE_KIND_APPLICATION;
    md->update_attempted = 1u;
    md->update_result = LAUNCHCORE_UPDATE_RESULT_FAILED;
    md->update_reason = (uint8_t)reason;
    return launchcore_metadata_commit(md) == LAUNCHCORE_METADATA_OK;
}
#endif

/* Every path that cannot boot an image ends here: the board's recovery
 * transport (LCRP) if it has one, then launchcore_recovery_hold(), which does
 * not return on target. main() never returns into the startup code. */
static int enter_recovery(void)
{
    launchcore_recovery_run();
    launchcore_recovery_hold();
    return 0;
}

int main(void)
{
    platform_early_init();
#if LAUNCHCORE_THERMAL
    /* Before the clocks go up: still too hot after a thermal power-down? */
    launchcore_thermal_boot_check();
#endif
    platform_clock_init();
#if LAUNCHCORE_THERMAL
    launchcore_thermal_boot_start();
#endif
    platform_external_ram_init();
    platform_external_flash_init();
    THERMAL_POLL();
    if (launchcore_storage_init() != LAUNCHCORE_STORAGE_OK) {
        return enter_recovery();
    }

    const launchcore_storage_driver_t *storage = launchcore_storage_driver();
    launchcore_metadata_t md;
    (void)launchcore_metadata_read_latest(&md);
    THERMAL_POLL();
    if (!launchcore_process_staged_bundle(&md)) {
        return enter_recovery();
    }
    THERMAL_POLL();
    launchcore_delta_status_t delta_status = launchcore_process_delta_update(&md);
    if (delta_status == LAUNCHCORE_DELTA_RETRY) {
        return enter_recovery();
    }
    THERMAL_POLL();
    launchcore_app_install_status_t install_status = launchcore_install_staged_application(&md);
    THERMAL_POLL();
    if (install_status == LAUNCHCORE_APP_INSTALL_RETRY) {
        return enter_recovery();
    }
    launchcore_slot_id_t pending_slot = (launchcore_slot_id_t)md.pending_slot;
    if (launchcore_slot_id_is_valid(pending_slot) &&
        launchcore_metadata_slot_state(&md, pending_slot) == LAUNCHCORE_SLOT_PENDING &&
        md.boot_attempts >= md.max_boot_attempts) {
        if (pending_slot == LAUNCHCORE_SLOT_A &&
            (md.flags & LAUNCHCORE_METADATA_FLAG_DELTA_ROLLBACK_AVAILABLE) != 0u) {
            md.flags |= LAUNCHCORE_METADATA_FLAG_DELTA_ROLLBACK_PENDING;
            if (launchcore_metadata_commit(&md) != LAUNCHCORE_METADATA_OK ||
                launchcore_process_delta_update(&md) != LAUNCHCORE_DELTA_ROLLED_BACK) {
                return enter_recovery();
            }
            pending_slot = LAUNCHCORE_SLOT_NONE;
        }
    }
    if (launchcore_slot_id_is_valid(pending_slot) &&
        launchcore_metadata_slot_state(&md, pending_slot) == LAUNCHCORE_SLOT_PENDING &&
        md.boot_attempts >= md.max_boot_attempts) {
        if (!reject_pending(&md, pending_slot, LAUNCHCORE_UPDATE_REASON_NOT_CONFIRMED)) {
            return enter_recovery();
        }
    }
    /* A factory/SWD flash over existing metadata: a valid image the record
     * does not name becomes a pending trial instead of being rejected. */
    if (launchcore_adopt_flashed_image(&md) == LAUNCHCORE_ADOPT_ERROR) {
        /* Not committed: continue from what is stored, not the in-memory
         * adoption (the boot loop then rejects the unnamed image). */
        (void)launchcore_metadata_read_latest(&md);
    }
    for (unsigned int attempt = 0u; attempt < 2u; ++attempt) {
        launchcore_slot_id_t slot = launchcore_select_slot(&md);
        if (slot == LAUNCHCORE_SLOT_NONE) break;

        launchcore_image_header_t header;
        bool pending = md.pending_slot == (uint8_t)slot &&
            launchcore_metadata_slot_state(&md, slot) == LAUNCHCORE_SLOT_PENDING;
        THERMAL_POLL();
        launchcore_update_reason_t failure_reason = launchcore_boot_check_slot(&md, slot, pending, &header);
        THERMAL_POLL();

        if (failure_reason != LAUNCHCORE_UPDATE_REASON_NONE) {
            if (pending) {
                if (!reject_pending(&md, slot, failure_reason)) break;
                continue;
            }
#if LAUNCHCORE_VERIFY_AT_BOOT
            /* A confirmed image that no longer verifies (signature, hash,
             * CRC, header) is never run: mark it bad and fall back to the
             * other slot, or recovery. A storage error is not proof of a bad
             * image, so it goes to recovery without touching the slot. */
            if (failure_reason != LAUNCHCORE_UPDATE_REASON_STORAGE &&
                reject_slot(&md, slot, failure_reason)) continue;
#endif
            break;
        }
        if (pending) {
            md.update_kind = LAUNCHCORE_UPDATE_KIND_APPLICATION;
            md.update_attempted = 1u;
            md.update_result = LAUNCHCORE_UPDATE_RESULT_VALIDATED;
            md.update_reason = LAUNCHCORE_UPDATE_REASON_NONE;
            ++md.boot_attempts;
            if (launchcore_metadata_commit(&md) != LAUNCHCORE_METADATA_OK) break;
        }
        if ((header.image_flags & LAUNCHCORE_IMAGE_FLAG_XIP) != 0u) {
            (void)storage->enable_memory_mapped();
        }
#if LAUNCHCORE_THERMAL
        /* Full speed for the application's own clock setup; boot-info tells
         * it the step the bootloader was at. */
        launchcore_thermal_boot_finish();
#endif
#if LAUNCHCORE_BOOT_INFO_ENABLE
        launchcore_boot_info_publish(&md, slot, pending, &header);
#endif
        launchcore_jump_to_image(header.vector_table_addr);
        break;
    }
    return enter_recovery();
}
