#include "launchcore/bundle.h"
#include "launchcore/config.h"
#include "launchcore/image.h"
#include "launchcore/signing.h"
#include "launchcore/metadata.h"
#include "launchcore/storage.h"
#include "launchcore/update.h"
#include "update_state.h"
#if LAUNCHCORE_BOOTLOADER_COPIES
#include "launchcore/bootloader_copies.h"
#endif
#if LAUNCHCORE_BOOT_INFO_ENABLE
#include "launchcore/boot_info.h"
#endif
#include <stdbool.h>
#include <string.h>

/*
 * Two ways to take a bundle, chosen by the storage layout:
 *
 * staged  the layout has an application staging area (or the bundle carries no
 *         application): the whole bundle is stored there and the bootloader
 *         takes it apart after the reset.
 * split   A/B slots without an application staging area: the bundle is taken
 *         apart while it arrives. The application is written straight to the
 *         inactive slot, as launchcore_update_begin/write/finish does, and the
 *         bootloader goes to the bootloader staging area behind a header of its
 *         own, as a bootloader-only bundle. Finish marks both in one metadata
 *         commit; the bootloader then updates itself first and boots the new
 *         application afterwards, with the code it has had since 3.0.0.
 */
#define SPLIT_HEADER_BYTES 192u /* header padded to every supported write unit */
#define SPLIT_ALIGNMENT 32u     /* so pieces of an aligned stream stay aligned */

typedef struct {
    bool active;
    uint32_t base;
    uint32_t size;
    uint32_t offset;
    bool split;
    bool split_ready; /* header complete, checked and staging prepared */
    bool app_started; /* launchcore_update_begin succeeded */
    launchcore_bundle_header_t header; /* split: as received */
} bundle_update_state_t;

static bundle_update_state_t state;

/* The version of the bootloader that runs on this board. The application's own
 * LAUNCHCORE_BOOTLOADER_VERSION is that of the bootloader built with it, which
 * is newer when only the application has been updated: a bundle with that
 * bootloader would then be taken for installed already. */
static uint32_t running_bootloader_version(void)
{
#if LAUNCHCORE_BOOT_INFO_ENABLE
    launchcore_boot_info_t info;
    if (launchcore_boot_info_read(&info) == LAUNCHCORE_BOOT_INFO_OK) return info.bootloader_version;
#endif
    return LAUNCHCORE_BOOTLOADER_VERSION;
}

static bool validate_bootloader_artifact(const launchcore_bundle_header_t *bundle)
{
    _Alignas(4) uint8_t chunk[LAUNCHCORE_VALIDATE_CHUNK_SIZE]; /* word runs for the CRC unit and HASH */
    launchcore_sha256_ctx_t sha256;
    uint32_t crc32 = 0u;
    uint32_t remaining = bundle->bootloader_size;
    uint32_t address = state.base + bundle->bootloader_offset;
    uint8_t hash[32];
    launchcore_sha256_init(&sha256);
    while (remaining > 0u) {
        uint32_t size = remaining < sizeof(chunk) ? remaining : sizeof(chunk);
        if (launchcore_storage_driver()->read(address, chunk, size) != LAUNCHCORE_STORAGE_OK) {
            launchcore_sha256_final(&sha256, hash); /* releases a hardware SHA-256 backend */
            return false;
        }
        crc32 = launchcore_crc32_update(crc32, chunk, size);
        launchcore_sha256_update(&sha256, chunk, size);
        address += size;
        remaining -= size;
    }
    bool hashed = launchcore_sha256_final(&sha256, hash);
    return hashed && crc32 == bundle->bootloader_crc32 &&
        memcmp(hash, bundle->bootloader_sha256, sizeof(hash)) == 0;
}

launchcore_status_t launchcore_bundle_update_begin(uint32_t bundle_size)
{
    if (state.active || bundle_size == 0u) return LAUNCHCORE_ERR_BAD_STATE;
    if (launchcore_storage_init() != LAUNCHCORE_STORAGE_OK) return LAUNCHCORE_ERR_FLASH;
    const launchcore_storage_layout_t *layout = launchcore_storage_driver()->layout();
    uint32_t base;
    uint32_t capacity;
    if (layout->app_staging_size == 0u && layout->slot_b_size != 0u && !layout->slot_b_is_delta) {
        if (bundle_size < sizeof(launchcore_bundle_header_t)) return LAUNCHCORE_ERR_BAD_IMAGE;
        uint32_t slot = layout->slot_a_size > layout->slot_b_size ? layout->slot_a_size : layout->slot_b_size;
        if (bundle_size > (uint64_t)slot + layout->bootloader_staging_size) return LAUNCHCORE_ERR_NO_SPACE;
        memset(&state, 0, sizeof(state));
        state.active = true;
        state.split = true;
        state.base = layout->bootloader_staging_base;
        state.size = bundle_size;
        return LAUNCHCORE_OK;
    }
    if (bundle_size <= layout->app_staging_size) {
        base = layout->app_staging_base;
        capacity = layout->app_staging_size;
    } else if (bundle_size <= layout->bootloader_staging_size) {
        base = layout->bootloader_staging_base;
        capacity = layout->bootloader_staging_size;
    } else {
        return LAUNCHCORE_ERR_NO_SPACE;
    }
    if (!launchcore_storage_range_preserves_persistent(base, capacity)) return LAUNCHCORE_ERR_BAD_STATE;
    if (launchcore_storage_driver()->erase(base, capacity) != LAUNCHCORE_STORAGE_OK) return LAUNCHCORE_ERR_FLASH;
    memset(&state, 0, sizeof(state));
    state.active = true;
    state.base = base;
    state.size = bundle_size;
    return LAUNCHCORE_OK;
}

/* The whole header has arrived: check it and prepare the staging area. */
static launchcore_status_t split_prepare(void)
{
    const launchcore_storage_driver_t *storage = launchcore_storage_driver();
    const launchcore_storage_layout_t *layout = storage->layout();
    const launchcore_bundle_header_t *bundle = &state.header;
    if (!launchcore_bundle_header_is_valid(bundle, state.size) || bundle->total_size != state.size ||
        bundle->bootloader_offset % SPLIT_ALIGNMENT != 0u || bundle->app_offset % SPLIT_ALIGNMENT != 0u) {
        return LAUNCHCORE_ERR_BAD_IMAGE;
    }
    if (bundle->app_size != 0u) {
        launchcore_metadata_t md;
        (void)launchcore_metadata_read_latest(&md);
        launchcore_slot_id_t target = launchcore_metadata_update_target(&md);
        if (!launchcore_slot_id_is_valid(target)) return LAUNCHCORE_ERR_BAD_STATE;
        if (bundle->app_size > launchcore_slot_size(target)) return LAUNCHCORE_ERR_NO_SPACE;
    }
    if (bundle->bootloader_size != 0u) {
        if (bundle->bootloader_offset < SPLIT_HEADER_BYTES) return LAUNCHCORE_ERR_BAD_IMAGE;
        if (bundle->bootloader_offset > layout->bootloader_staging_size ||
            bundle->bootloader_size > layout->bootloader_staging_size - bundle->bootloader_offset) {
            return LAUNCHCORE_ERR_NO_SPACE;
        }
        if (!launchcore_bootloader_signature_size_ok(bundle->bootloader_signature_size)) return LAUNCHCORE_ERR_BAD_IMAGE;
#if LAUNCHCORE_BOOTLOADER_COPIES
        if (!launchcore_bootloader_may_update()) return LAUNCHCORE_ERR_BAD_STATE;
#endif
        if (!launchcore_storage_range_preserves_persistent(state.base, layout->bootloader_staging_size)) {
            return LAUNCHCORE_ERR_BAD_STATE;
        }
        if (storage->erase(state.base, layout->bootloader_staging_size) != LAUNCHCORE_STORAGE_OK) {
            return LAUNCHCORE_ERR_FLASH;
        }
        _Alignas(4) uint8_t raw[SPLIT_HEADER_BYTES];
        launchcore_bundle_header_t staged = *bundle;
        staged.total_size = bundle->bootloader_offset + bundle->bootloader_size;
        staged.app_offset = 0u;
        staged.app_size = 0u;
        memset(staged.app_sha256, 0, sizeof(staged.app_sha256));
        staged.header_crc32 = launchcore_bundle_header_crc(&staged);
        memset(raw, 0xFF, sizeof(raw));
        memcpy(raw, &staged, sizeof(staged));
        if (storage->write(state.base, raw, sizeof(raw)) != LAUNCHCORE_STORAGE_OK) return LAUNCHCORE_ERR_FLASH;
    }
    state.split_ready = true;
    return LAUNCHCORE_OK;
}

static launchcore_status_t split_write_app(const uint8_t *data, uint32_t len)
{
    if (!state.app_started) {
        launchcore_update_info_t info;
        memset(&info, 0, sizeof(info));
        info.image_size = state.header.app_size;
        memcpy(info.expected_sha256, state.header.app_sha256, sizeof(info.expected_sha256));
        launchcore_status_t status = launchcore_update_begin(&info);
        if (status != LAUNCHCORE_OK) return status;
        state.app_started = true;
    }
    launchcore_status_t status = launchcore_update_write(data, len);
    const launchcore_update_state_t *app = launchcore_update_state();
    launchcore_image_header_t image;
    if (status != LAUNCHCORE_OK || app->offset < sizeof(image) || app->offset - len >= sizeof(image)) return status;
    /* The image header is complete: refuse an image for the other slot now,
     * not after the whole transfer. */
    if (launchcore_storage_driver()->read(app->write_base, &image, sizeof(image)) != LAUNCHCORE_STORAGE_OK) {
        return LAUNCHCORE_ERR_FLASH;
    }
    return launchcore_image_validate_header(&image) == LAUNCHCORE_IMAGE_OK &&
        image.slot_base_addr == app->write_base ? LAUNCHCORE_OK : LAUNCHCORE_ERR_BAD_IMAGE;
}

/* The part of data (at stream offset at) inside [start, start + size). */
static const uint8_t *overlap(const uint8_t *data, uint32_t at, uint32_t len, uint32_t start, uint32_t size,
    uint32_t *first, uint32_t *count)
{
    uint32_t from = at > start ? at : start;
    uint32_t to = at + len < start + size ? at + len : start + size;
    *count = size != 0u && to > from ? to - from : 0u;
    *first = from;
    return *count != 0u ? data + (from - at) : NULL;
}

static launchcore_status_t split_write(const uint8_t *data, uint32_t len)
{
    const launchcore_bundle_header_t *bundle = &state.header;
    if (state.offset < sizeof(state.header)) {
        uint32_t part = (uint32_t)sizeof(state.header) - state.offset;
        if (part > len) part = len;
        memcpy((uint8_t *)&state.header + state.offset, data, part);
        if (state.offset + part == sizeof(state.header)) {
            launchcore_status_t status = split_prepare();
            if (status != LAUNCHCORE_OK) return status;
        }
    }
    if (state.split_ready) {
        uint32_t first, count;
        const uint8_t *piece = overlap(data, state.offset, len, bundle->bootloader_offset, bundle->bootloader_size,
            &first, &count);
        if (piece != NULL &&
            launchcore_storage_driver()->write(state.base + first, piece, count) != LAUNCHCORE_STORAGE_OK) {
            return LAUNCHCORE_ERR_FLASH;
        }
        piece = overlap(data, state.offset, len, bundle->app_offset, bundle->app_size, &first, &count);
        if (piece != NULL) {
            launchcore_status_t status = split_write_app(piece, count);
            if (status != LAUNCHCORE_OK) return status;
        }
    }
    state.offset += len;
    return LAUNCHCORE_OK;
}

static launchcore_status_t split_finish(void)
{
    const launchcore_bundle_header_t *bundle = &state.header;
    if (!state.split_ready) return LAUNCHCORE_ERR_BAD_IMAGE;
    if (bundle->bootloader_size != 0u && !validate_bootloader_artifact(bundle)) return LAUNCHCORE_ERR_BAD_IMAGE;
    launchcore_metadata_t md;
    (void)launchcore_metadata_read_latest(&md);
    if (bundle->app_size != 0u) {
        launchcore_status_t status = launchcore_update_complete(&md);
        if (status != LAUNCHCORE_OK) return status;
    }
    if (bundle->bootloader_size != 0u && bundle->bootloader_version > running_bootloader_version()) {
        md.flags |= LAUNCHCORE_METADATA_FLAG_BOOTLOADER_UPDATE_PENDING;
        md.staged_bundle_base = state.base;
        md.staged_bundle_size = bundle->bootloader_offset + bundle->bootloader_size;
        md.update_kind = LAUNCHCORE_UPDATE_KIND_BOOTLOADER;
        md.update_attempted = 0u;
        md.update_result = LAUNCHCORE_UPDATE_RESULT_PENDING;
        md.update_reason = LAUNCHCORE_UPDATE_REASON_NONE;
    } else if (bundle->app_size == 0u) {
        md.update_kind = LAUNCHCORE_UPDATE_KIND_BOOTLOADER;
        md.update_attempted = 0u;
        md.update_result = LAUNCHCORE_UPDATE_RESULT_SUCCESS;
        md.update_reason = LAUNCHCORE_UPDATE_REASON_NONE;
    }
    if (launchcore_metadata_commit(&md) != LAUNCHCORE_METADATA_OK) return LAUNCHCORE_ERR_METADATA;
    if (state.app_started) launchcore_update_state()->active = false;
    state.active = false;
    return LAUNCHCORE_OK;
}

launchcore_status_t launchcore_bundle_update_write(const void *data, size_t len)
{
    if (!state.active || data == NULL) return LAUNCHCORE_ERR_BAD_STATE;
    if (state.offset > state.size || len > state.size - state.offset) return LAUNCHCORE_ERR_NO_SPACE;
    if (state.split) return split_write((const uint8_t *)data, (uint32_t)len);
    if (launchcore_storage_driver()->write(state.base + state.offset, data, (uint32_t)len) != LAUNCHCORE_STORAGE_OK) {
        return LAUNCHCORE_ERR_FLASH;
    }
    state.offset += (uint32_t)len;
    return LAUNCHCORE_OK;
}

launchcore_status_t launchcore_bundle_update_finish(void)
{
    if (!state.active || state.offset != state.size) return LAUNCHCORE_ERR_BAD_STATE;
    if (state.split) return split_finish();
    launchcore_bundle_header_t bundle;
    if (launchcore_storage_driver()->read(state.base, &bundle, sizeof(bundle)) != LAUNCHCORE_STORAGE_OK) {
        return LAUNCHCORE_ERR_FLASH;
    }
    if (!launchcore_bundle_header_is_valid(&bundle, state.size) || bundle.total_size != state.size) {
        return LAUNCHCORE_ERR_BAD_IMAGE;
    }
    if (bundle.bootloader_size != 0u && !validate_bootloader_artifact(&bundle)) return LAUNCHCORE_ERR_BAD_IMAGE;
    /* Refuse early what the bootloader would refuse: an unsigned bootloader
     * for a signing build; no-sign builds take 0 or 64 bytes. */
    if (bundle.bootloader_size != 0u &&
        !launchcore_bootloader_signature_size_ok(bundle.bootloader_signature_size)) {
        return LAUNCHCORE_ERR_BAD_IMAGE;
    }

    launchcore_image_header_t app_header;
    if (bundle.app_size != 0u) {
        const launchcore_storage_layout_t *layout = launchcore_storage_driver()->layout();
        if (state.base != layout->app_staging_base) return LAUNCHCORE_ERR_BAD_STATE;
        uint32_t app_addr = state.base + bundle.app_offset;
        if (launchcore_storage_driver()->read(app_addr, &app_header, sizeof(app_header)) != LAUNCHCORE_STORAGE_OK) {
            return LAUNCHCORE_ERR_FLASH;
        }
        if (launchcore_image_validate_header(&app_header) != LAUNCHCORE_IMAGE_OK ||
            launchcore_image_check_signing_policy(&app_header) != LAUNCHCORE_IMAGE_OK ||
            app_header.header_size > bundle.app_size ||
            app_header.image_size != bundle.app_size - app_header.header_size ||
            launchcore_image_validate_stored(&app_header, app_addr + app_header.header_size) != LAUNCHCORE_IMAGE_OK ||
            memcmp(bundle.app_sha256, app_header.image_sha256, sizeof(bundle.app_sha256)) != 0) {
            return LAUNCHCORE_ERR_BAD_IMAGE;
        }
    }

    launchcore_metadata_t md;
    (void)launchcore_metadata_read_latest(&md);
    md.staged_bundle_base = state.base;
    md.staged_bundle_size = state.size;
    md.update_attempted = 0u;
    md.update_result = LAUNCHCORE_UPDATE_RESULT_PENDING;
    md.update_reason = LAUNCHCORE_UPDATE_REASON_NONE;
    launchcore_slot_id_t app_target = launchcore_storage_driver()->layout()->slot_b_size == 0u ? LAUNCHCORE_SLOT_A :
        launchcore_metadata_update_target(&md);
    bool bootloader_first = bundle.bootloader_size != 0u && bundle.bootloader_version > running_bootloader_version();
    if (bundle.app_size != 0u && !bootloader_first) {
        if (!launchcore_slot_id_is_valid(app_target)) return LAUNCHCORE_ERR_BAD_STATE;
        if (app_header.slot_base_addr != launchcore_slot_base(app_target)) return LAUNCHCORE_ERR_BAD_IMAGE;
    }
    if (bootloader_first) {
        md.flags |= LAUNCHCORE_METADATA_FLAG_BOOTLOADER_UPDATE_PENDING;
        md.update_kind = LAUNCHCORE_UPDATE_KIND_BOOTLOADER;
    } else if (bundle.app_size != 0u) {
        md.flags |= LAUNCHCORE_METADATA_FLAG_APP_INSTALL_PENDING;
        md.update_slot = (uint8_t)app_target;
        md.staged_app_addr = state.base + bundle.app_offset;
        md.staged_app_size = bundle.app_size;
        md.staged_app_version = launchcore_image_packed_version(&app_header);
        memcpy(md.staged_app_hash, bundle.app_sha256, sizeof(md.staged_app_hash));
        md.update_kind = LAUNCHCORE_UPDATE_KIND_APPLICATION;
    } else {
        md.update_kind = LAUNCHCORE_UPDATE_KIND_BOOTLOADER;
        md.update_result = LAUNCHCORE_UPDATE_RESULT_SUCCESS;
    }
    if (launchcore_metadata_commit(&md) != LAUNCHCORE_METADATA_OK) return LAUNCHCORE_ERR_METADATA;
    state.active = false;
    return LAUNCHCORE_OK;
}

launchcore_status_t launchcore_bundle_update_abort(void)
{
    if (!state.active) return LAUNCHCORE_ERR_BAD_STATE;
    if (state.app_started) (void)launchcore_update_abort();
    state.active = false;
    return LAUNCHCORE_OK;
}
