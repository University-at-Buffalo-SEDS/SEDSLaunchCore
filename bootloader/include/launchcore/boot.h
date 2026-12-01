#pragma once

#include <stdint.h>
#include "launchcore/metadata.h"

#include "launchcore/image.h"
#include "launchcore/update_status.h"

launchcore_slot_id_t launchcore_select_slot(const launchcore_metadata_t *md);
/* Boot-path check of the image in `slot` before the bootloader jumps to it.
 * Always: readable header, valid header, fits the slot, and slot_base_addr
 * equal to the slot's base (an image linked for the other slot would execute
 * the wrong slot's code). When `full` is set (pending images), or always with
 * LAUNCHCORE_VERIFY_AT_BOOT, the payload CRC32/SHA-256, the signature and the
 * metadata hash are verified as well. Returns
 * LAUNCHCORE_UPDATE_REASON_NONE and fills *header when the slot may boot. */
launchcore_update_reason_t launchcore_boot_check_slot(const launchcore_metadata_t *md,
    launchcore_slot_id_t slot, bool full, launchcore_image_header_t *header);
/* Adoption of an image written to Slot A outside the update protocol (a
 * factory or SWD flash over existing metadata). When Slot A holds an image
 * whose SHA-256 differs from the one the newest metadata record names, and
 * that image passes every boot check (header, slot, CRC-32, SHA-256 and, on a
 * signing bootloader, the Ed25519 signature by a built-in key), the
 * bootloader commits a new record that makes it the PENDING trial image
 * (boot_attempts 0). The application's launchcore_confirm_boot() completes it
 * and the normal trial/rollback rules apply. Not done for blank metadata (no
 * valid record), while an update or recovery owns the slot, or while another
 * slot is pending. docs/boot_flow.md. */
typedef enum {
    LAUNCHCORE_ADOPT_NONE = 0, /* nothing to adopt; md unchanged */
    LAUNCHCORE_ADOPT_PENDING,  /* adopted and committed */
    LAUNCHCORE_ADOPT_ERROR,    /* the metadata commit failed */
} launchcore_adopt_status_t;

launchcore_adopt_status_t launchcore_adopt_flashed_image(launchcore_metadata_t *md);
/* Policy hook (weak, default: allow): return false to refuse adopting
 * `header`, e.g. an anti-rollback floor. Refused images take the normal path:
 * a slot whose image the metadata does not name is not booted. */
bool launchcore_adopt_image_allowed(const launchcore_metadata_t *md, launchcore_slot_id_t slot,
    const launchcore_image_header_t *header);

typedef enum {
    LAUNCHCORE_APP_INSTALL_NONE = 0,
    LAUNCHCORE_APP_INSTALL_READY,
    LAUNCHCORE_APP_INSTALL_REJECTED,
    LAUNCHCORE_APP_INSTALL_RETRY,
} launchcore_app_install_status_t;

launchcore_app_install_status_t launchcore_install_staged_application(launchcore_metadata_t *md);
void launchcore_jump_to_image(uint32_t vector_table_addr);
