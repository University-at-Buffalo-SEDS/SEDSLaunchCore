#pragma once

#include <stdint.h>
#include "launchcore/metadata.h"

#include "launchcore/image.h"
#include "launchcore/update_status.h"

launchcore_slot_id_t launchcore_select_slot(const launchcore_metadata_t *md);
/* Boot-path check of the image in `slot` before the bootloader jumps to it.
 * Always: readable header, valid header, fits the slot, and slot_base_addr
 * equal to the slot's base (an image linked for the other slot would execute
 * the wrong slot's code). When `full` is set (pending images) the payload
 * CRC32/SHA-256 and the metadata hash are verified as well. Returns
 * LAUNCHCORE_UPDATE_REASON_NONE and fills *header when the slot may boot. */
launchcore_update_reason_t launchcore_boot_check_slot(const launchcore_metadata_t *md,
    launchcore_slot_id_t slot, bool full, launchcore_image_header_t *header);
typedef enum {
    LAUNCHCORE_APP_INSTALL_NONE = 0,
    LAUNCHCORE_APP_INSTALL_READY,
    LAUNCHCORE_APP_INSTALL_REJECTED,
    LAUNCHCORE_APP_INSTALL_RETRY,
} launchcore_app_install_status_t;

launchcore_app_install_status_t launchcore_install_staged_application(launchcore_metadata_t *md);
void launchcore_jump_to_image(uint32_t vector_table_addr);
