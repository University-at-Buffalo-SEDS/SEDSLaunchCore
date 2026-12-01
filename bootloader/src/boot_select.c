#include "launchcore/boot.h"
#include "launchcore/config.h"
#include "launchcore/metadata.h"
#include "launchcore/platform.h"
#include "launchcore/signing.h"
#include "launchcore/storage.h"
#include <stddef.h>
#include <string.h>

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
        if (launchcore_metadata_slot_bootable(md, pending) && md->boot_attempts < md->max_boot_attempts) {
            return pending;
        }
        if (launchcore_metadata_slot_bootable(md, (launchcore_slot_id_t)md->confirmed_slot)) {
            return (launchcore_slot_id_t)md->confirmed_slot;
        }
        return LAUNCHCORE_SLOT_NONE;
    }

    if (launchcore_metadata_slot_bootable(md, (launchcore_slot_id_t)md->confirmed_slot)) {
        return (launchcore_slot_id_t)md->confirmed_slot;
    }

    bool a = launchcore_metadata_slot_bootable(md, LAUNCHCORE_SLOT_A);
    bool b = launchcore_metadata_slot_bootable(md, LAUNCHCORE_SLOT_B);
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
    if (status == LAUNCHCORE_IMAGE_ERR_UNSIGNED) return LAUNCHCORE_UPDATE_REASON_UNSIGNED;
    if (status == LAUNCHCORE_IMAGE_ERR_SIGNATURE) {
        return LAUNCHCORE_UPDATE_REASON_SIGNATURE;
    }
    return LAUNCHCORE_UPDATE_REASON_HEADER;
}

/* Every check of the image in `slot` except the comparison with the hash the
 * metadata records for it. */
static launchcore_update_reason_t check_slot_image(launchcore_slot_id_t slot, bool full,
    launchcore_image_header_t *header)
{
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
    status = launchcore_image_check_signing_policy(header);
    if (status != LAUNCHCORE_IMAGE_OK) return image_failure_reason(status);
    if (!full) return LAUNCHCORE_UPDATE_REASON_NONE;
    status = launchcore_image_validate_stored(header, base + header->header_size);
    if (status != LAUNCHCORE_IMAGE_OK) return image_failure_reason(status);
    status = launchcore_image_authenticate(header);
    if (status != LAUNCHCORE_IMAGE_OK) return image_failure_reason(status);
    return LAUNCHCORE_UPDATE_REASON_NONE;
}

launchcore_update_reason_t launchcore_boot_check_slot(const launchcore_metadata_t *md,
    launchcore_slot_id_t slot, bool full, launchcore_image_header_t *header)
{
    if (md == NULL || header == NULL || !launchcore_slot_id_is_valid(slot)) return LAUNCHCORE_UPDATE_REASON_HEADER;
    launchcore_update_reason_t reason = check_slot_image(slot, full || LAUNCHCORE_VERIFY_AT_BOOT, header);
    if (reason != LAUNCHCORE_UPDATE_REASON_NONE) return reason;
    /* Also without a payload check (no-sign builds): the slot must hold the
     * image the metadata names. A different valid image was adopted before
     * this check (launchcore_adopt_flashed_image); one that is still unnamed
     * failed adoption's full check. */
    const uint8_t *expected = slot == LAUNCHCORE_SLOT_A ? md->slot_a_hash : md->slot_b_hash;
    if (memcmp(expected, header->image_sha256, LAUNCHCORE_HASH_SHA256_SIZE) != 0) {
        return LAUNCHCORE_UPDATE_REASON_METADATA_HASH;
    }
    return LAUNCHCORE_UPDATE_REASON_NONE;
}

/* Anti-rollback policy point for adoption (docs/security_model.md). The
 * default adopts any image that verifies, older versions included. */
__attribute__((weak)) bool launchcore_adopt_image_allowed(const launchcore_metadata_t *md,
    launchcore_slot_id_t slot, const launchcore_image_header_t *header)
{
    (void)md;
    (void)slot;
    (void)header;
    return true;
}

/* Metadata states in which slot A belongs to an update or recovery in
 * progress: the bootloader's own update steps own the slot, not adoption. */
#define ADOPT_BLOCKING_FLAGS (LAUNCHCORE_METADATA_FLAG_RECOVERY_REQUESTED | \
    LAUNCHCORE_METADATA_FLAG_BOOTLOADER_UPDATE_PENDING | LAUNCHCORE_METADATA_FLAG_APP_INSTALL_PENDING | \
    LAUNCHCORE_METADATA_FLAG_DELTA_UPDATE_PENDING | LAUNCHCORE_METADATA_FLAG_DELTA_ROLLBACK_PENDING | \
    LAUNCHCORE_METADATA_FLAG_DELTA_APPLY_STARTED | LAUNCHCORE_METADATA_FLAG_DELTA_ROLLBACK_STARTED)

launchcore_adopt_status_t launchcore_adopt_flashed_image(launchcore_metadata_t *md)
{
    /* Sequence 0 is launchcore_metadata_init_default(): no record was read
     * (blank metadata keeps its meaning of "wait in recovery"). */
    if (md == NULL || md->sequence == 0u || (md->flags & ADOPT_BLOCKING_FLAGS) != 0u ||
        platform_recovery_requested()) {
        return LAUNCHCORE_ADOPT_NONE;
    }
    const launchcore_slot_id_t slot = LAUNCHCORE_SLOT_A;
    if (launchcore_metadata_slot_state(md, slot) == LAUNCHCORE_SLOT_WRITING ||
        md->update_slot == (uint8_t)slot ||
        (launchcore_slot_id_is_valid((launchcore_slot_id_t)md->pending_slot) && md->pending_slot != (uint8_t)slot)) {
        return LAUNCHCORE_ADOPT_NONE;
    }
    launchcore_image_header_t header;
    if (launchcore_storage_driver()->read(launchcore_slot_base(slot), &header, sizeof(header)) !=
            LAUNCHCORE_STORAGE_OK ||
        launchcore_image_validate_header(&header) != LAUNCHCORE_IMAGE_OK) {
        return LAUNCHCORE_ADOPT_NONE;
    }
    /* The image the record names is adopted again only when the slot was
     * rejected for something other than an unconfirmed trial (e.g. after an
     * unsigned or corrupt image, re-flashing the previous good image); an
     * image whose own trial failed never gets another one this way. */
    if (memcmp(header.image_sha256, md->slot_a_hash, LAUNCHCORE_HASH_SHA256_SIZE) == 0 &&
        (launchcore_metadata_slot_state(md, slot) != LAUNCHCORE_SLOT_BAD ||
         (md->flags & LAUNCHCORE_METADATA_FLAG_TRIAL_FAILED(slot)) != 0u)) {
        return LAUNCHCORE_ADOPT_NONE; /* nothing new in the slot */
    }
    if (check_slot_image(slot, true, &header) != LAUNCHCORE_UPDATE_REASON_NONE ||
        !launchcore_adopt_image_allowed(md, slot, &header)) {
        return LAUNCHCORE_ADOPT_NONE; /* the boot loop rejects it as before */
    }
    if (md->confirmed_slot == (uint8_t)slot) {
        md->confirmed_slot = LAUNCHCORE_SLOT_NONE;
        md->active_slot = LAUNCHCORE_SLOT_NONE;
    }
    launchcore_metadata_set_slot_state(md, slot, LAUNCHCORE_SLOT_PENDING);
    memcpy(md->slot_a_hash, header.image_sha256, LAUNCHCORE_HASH_SHA256_SIZE);
    md->slot_a_version = launchcore_image_packed_version(&header);
    md->pending_slot = (uint8_t)slot;
    md->update_slot = LAUNCHCORE_SLOT_NONE;
    md->boot_attempts = 0u;
    /* A reverse delta describes the image that was replaced, not this one. */
    md->flags &= ~(LAUNCHCORE_METADATA_FLAG_DELTA_ROLLBACK_AVAILABLE | LAUNCHCORE_METADATA_FLAG_TRIAL_FAILED(slot));
    md->update_kind = LAUNCHCORE_UPDATE_KIND_APPLICATION;
    md->update_attempted = 1u;
    md->update_result = LAUNCHCORE_UPDATE_RESULT_PENDING;
    md->update_reason = LAUNCHCORE_UPDATE_REASON_NONE;
    return launchcore_metadata_commit(md) == LAUNCHCORE_METADATA_OK ?
        LAUNCHCORE_ADOPT_PENDING : LAUNCHCORE_ADOPT_ERROR;
}
