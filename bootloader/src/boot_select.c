#include "launchcore/boot.h"
#include "launchcore/metadata.h"
#include "launchcore/platform.h"
#include "launchcore/storage.h"
#include <stddef.h>
#include <string.h>

static bool slot_bootable(const launchcore_metadata_t *md, launchcore_slot_id_t slot)
{
    launchcore_slot_state_t state = launchcore_metadata_slot_state(md, slot);
    return state == LAUNCHCORE_SLOT_PENDING ||
           state == LAUNCHCORE_SLOT_CONFIRMED ||
           state == LAUNCHCORE_SLOT_VALID_ROLLBACK;
}

__attribute__((weak)) bool platform_recovery_requested(void)
{
    return false;
}

launchcore_slot_id_t launchcore_select_slot(const launchcore_metadata_t *md)
{
    if (md == NULL || platform_recovery_requested() ||
        (md->flags & LAUNCHCORE_METADATA_FLAG_RECOVERY_REQUESTED) != 0u) {
        return LAUNCHCORE_SLOT_NONE;
    }

    if (launchcore_slot_id_is_valid((launchcore_slot_id_t)md->pending_slot)) {
        launchcore_slot_id_t pending = (launchcore_slot_id_t)md->pending_slot;
        if (slot_bootable(md, pending) && md->boot_attempts < md->max_boot_attempts) {
            return pending;
        }
        if (slot_bootable(md, (launchcore_slot_id_t)md->confirmed_slot)) {
            return (launchcore_slot_id_t)md->confirmed_slot;
        }
        return LAUNCHCORE_SLOT_NONE;
    }

    if (slot_bootable(md, (launchcore_slot_id_t)md->confirmed_slot)) {
        return (launchcore_slot_id_t)md->confirmed_slot;
    }

    bool a = slot_bootable(md, LAUNCHCORE_SLOT_A);
    bool b = slot_bootable(md, LAUNCHCORE_SLOT_B);
    if (a && b) return md->slot_b_version > md->slot_a_version ? LAUNCHCORE_SLOT_B : LAUNCHCORE_SLOT_A;
    if (a) return LAUNCHCORE_SLOT_A;
    if (b) return LAUNCHCORE_SLOT_B;
    return LAUNCHCORE_SLOT_NONE;
}

static launchcore_update_reason_t image_failure_reason(launchcore_image_status_t status)
{
    if (status == LAUNCHCORE_IMAGE_ERR_SIZE) return LAUNCHCORE_UPDATE_REASON_SIZE;
    if (status == LAUNCHCORE_IMAGE_ERR_IMAGE_CRC) return LAUNCHCORE_UPDATE_REASON_CRC32;
    if (status == LAUNCHCORE_IMAGE_ERR_IMAGE_HASH) return LAUNCHCORE_UPDATE_REASON_SHA256;
    if (status == LAUNCHCORE_IMAGE_ERR_STORAGE) return LAUNCHCORE_UPDATE_REASON_STORAGE;
    return LAUNCHCORE_UPDATE_REASON_HEADER;
}

launchcore_update_reason_t launchcore_boot_check_slot(const launchcore_metadata_t *md,
    launchcore_slot_id_t slot, bool full, launchcore_image_header_t *header)
{
    if (md == NULL || header == NULL || !launchcore_slot_id_is_valid(slot)) return LAUNCHCORE_UPDATE_REASON_HEADER;
    uint32_t base = launchcore_slot_base(slot);
    uint32_t slot_size = launchcore_slot_size(slot);
    if (launchcore_storage_driver()->read(base, header, sizeof(*header)) != LAUNCHCORE_STORAGE_OK) {
        return LAUNCHCORE_UPDATE_REASON_STORAGE;
    }
    launchcore_image_status_t status = launchcore_image_validate_header(header);
    if (status != LAUNCHCORE_IMAGE_OK) return image_failure_reason(status);
    if (header->header_size > slot_size || header->image_size > slot_size - header->header_size) {
        return LAUNCHCORE_UPDATE_REASON_SIZE;
    }
    if (header->slot_base_addr != base) return LAUNCHCORE_UPDATE_REASON_SLOT_MISMATCH;
    if (!full) return LAUNCHCORE_UPDATE_REASON_NONE;
    status = launchcore_image_validate_stored(header, base + header->header_size);
    if (status != LAUNCHCORE_IMAGE_OK) return image_failure_reason(status);
    const uint8_t *expected = slot == LAUNCHCORE_SLOT_A ? md->slot_a_hash : md->slot_b_hash;
    if (memcmp(expected, header->image_sha256, LAUNCHCORE_HASH_SHA256_SIZE) != 0) {
        return LAUNCHCORE_UPDATE_REASON_METADATA_HASH;
    }
    return LAUNCHCORE_UPDATE_REASON_NONE;
}
