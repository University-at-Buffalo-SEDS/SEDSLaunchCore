/*
 * Storing a provisioning record (bootloader only). See
 * launchcore/provision.h and docs/provisioning.md.
 */
#include "launchcore/provision.h"
#include "launchcore/image.h"
#include "launchcore/signing.h"
#include "launchcore/storage.h"
#include <string.h>

_Static_assert(LAUNCHCORE_PROVISION_PREFIX == LAUNCHCORE_SIGNING_DOMAIN_SIZE,
    "the blob prefix holds the signature domain");
_Static_assert(LAUNCHCORE_PROVISION_WRITE_ALIGN != 0u &&
    (LAUNCHCORE_PROVISION_WRITE_ALIGN & (LAUNCHCORE_PROVISION_WRITE_ALIGN - 1u)) == 0u,
    "LAUNCHCORE_PROVISION_WRITE_ALIGN is a power of two");

static bool all_zero(const uint8_t *p, size_t len)
{
    uint8_t any = 0u;
    for (size_t i = 0; i < len; ++i) any |= p[i];
    return any == 0u;
}

static bool overlaps(uint32_t base, uint32_t size, uint32_t other_base, uint32_t other_size)
{
    return size != 0u && other_size != 0u && (uint64_t)base < (uint64_t)other_base + other_size &&
        (uint64_t)other_base < (uint64_t)base + size;
}

/* The provisioning region must not share a byte with any other region: its
 * erase would destroy them. */
static bool region_is_separate(const launchcore_storage_layout_t *l)
{
    const uint32_t regions[][2] = {
        {l->slot_a_base, l->slot_a_size}, {l->slot_b_base, l->slot_b_size},
        {l->metadata0_base, l->metadata_size}, {l->metadata1_base, l->metadata_size},
        {l->bootloader_base, l->bootloader_size}, {l->bootloader_staging_base, l->bootloader_staging_size},
        {l->bootloader_copy_base[0], l->bootloader_copy_base[0] != 0u ? l->bootloader_staging_size : 0u},
        {l->bootloader_copy_base[1], l->bootloader_copy_base[1] != 0u ? l->bootloader_staging_size : 0u},
        {l->app_staging_base, l->app_staging_size}, {l->persistent_data_base, l->persistent_data_size},
    };
    for (size_t i = 0; i < sizeof(regions) / sizeof(regions[0]); ++i) {
        if (overlaps(l->provision_base, l->provision_size, regions[i][0], regions[i][1])) return false;
    }
    return true;
}

/* Signature policy for provisioning blobs; buffer[0..15] is scratch for the
 * signature domain, the blob follows. */
static launchcore_provision_status_t authenticate(uint8_t *buffer, size_t blob_len,
    const launchcore_provision_header_t *header)
{
    const uint8_t *signature = &buffer[LAUNCHCORE_PROVISION_PREFIX + blob_len - LAUNCHCORE_PROVISION_SIGNATURE_SIZE];
    bool signed_blob = (header->flags & LAUNCHCORE_PROVISION_FLAG_SIGNED) != 0u;
#if LAUNCHCORE_SIGNING
    if (!signed_blob || header->key_id == 0u) return LAUNCHCORE_PROVISION_ERR_SIGNATURE;
    launchcore_signing_domain(buffer, LAUNCHCORE_SIGNING_DOMAIN_PROVISION);
    if (!launchcore_ed25519_verify(header->key_id, signature, buffer,
            LAUNCHCORE_PROVISION_PREFIX + blob_len - LAUNCHCORE_PROVISION_SIGNATURE_SIZE)) {
        return LAUNCHCORE_PROVISION_ERR_SIGNATURE;
    }
#else
    /* No-sign: signed blobs are accepted without a check (no keys); an
     * unsigned one must not pretend to carry a signature. */
    if (!signed_blob && (header->key_id != 0u || !all_zero(signature, LAUNCHCORE_PROVISION_SIGNATURE_SIZE))) {
        return LAUNCHCORE_PROVISION_ERR_SIGNATURE;
    }
#endif
    return LAUNCHCORE_PROVISION_OK;
}

launchcore_provision_status_t launchcore_provision_install(uint8_t *buffer, size_t blob_len)
{
    if (buffer == NULL) return LAUNCHCORE_PROVISION_ERR_FORMAT;
    uint8_t *blob = &buffer[LAUNCHCORE_PROVISION_PREFIX];
    launchcore_provision_header_t header;
    launchcore_provision_status_t status = launchcore_provision_check_blob(blob, blob_len, &header);
    if (status != LAUNCHCORE_PROVISION_OK) return status;

    const launchcore_storage_driver_t *storage = launchcore_storage_driver();
    const launchcore_storage_layout_t *layout = storage != NULL && storage->layout != NULL ? storage->layout() : NULL;
    size_t record_size = LAUNCHCORE_PROVISION_PREFIX + blob_len;
    size_t padded = (record_size + LAUNCHCORE_PROVISION_WRITE_ALIGN - 1u) & ~(size_t)(LAUNCHCORE_PROVISION_WRITE_ALIGN - 1u);
    if (layout == NULL || layout->provision_size == 0u || !region_is_separate(layout)) {
        return LAUNCHCORE_PROVISION_ERR_UNSUPPORTED;
    }
    if (padded > layout->provision_size) return LAUNCHCORE_PROVISION_ERR_FORMAT;

    status = authenticate(buffer, blob_len, &header);
    if (status != LAUNCHCORE_PROVISION_OK) return status;

    if (!all_zero(header.device_uid, sizeof(header.device_uid))) {
        uint8_t uid[LAUNCHCORE_PROVISION_UID_SIZE];
        memset(uid, 0, sizeof(uid));
        if (!launchcore_platform_device_uid(uid) || memcmp(uid, header.device_uid, sizeof(uid)) != 0) {
            return LAUNCHCORE_PROVISION_ERR_DEVICE;
        }
    }

    /* Sequence: strictly newer than the stored record, so an old signed blob
     * (e.g. holding a retired key) cannot be replayed. Resending exactly the
     * stored blob succeeds without touching flash. A corrupt or missing
     * record accepts any sequence. */
    launchcore_provision_info_t current;
    status = launchcore_provision_info(&current);
    if (status == LAUNCHCORE_PROVISION_ERR_STORAGE || status == LAUNCHCORE_PROVISION_ERR_UNSUPPORTED) return status;
    if (status == LAUNCHCORE_PROVISION_OK) {
        uint8_t digest[32];
        if (!launchcore_sha256(blob, blob_len, digest)) return LAUNCHCORE_PROVISION_ERR_STORAGE;
        if (header.sequence == current.sequence && current.blob_size == blob_len &&
            memcmp(digest, current.sha256, sizeof(digest)) == 0) {
            return LAUNCHCORE_PROVISION_OK;
        }
        if (header.sequence <= current.sequence) return LAUNCHCORE_PROVISION_ERR_ROLLBACK;
    }

    /* Record header in the prefix, zero padding after the blob. */
    launchcore_provision_record_t record;
    record.magic = LAUNCHCORE_PROVISION_RECORD_MAGIC;
    record.blob_size = (uint32_t)blob_len;
    record.blob_crc32 = launchcore_crc32(blob, blob_len);
    record.record_crc32 = launchcore_crc32(&record, offsetof(launchcore_provision_record_t, record_crc32));
    memcpy(buffer, &record, sizeof(record));
    memset(&buffer[record_size], 0, padded - record_size);

    if (storage->erase(layout->provision_base, layout->provision_size) != LAUNCHCORE_STORAGE_OK ||
        storage->write(layout->provision_base, buffer, (uint32_t)padded) != LAUNCHCORE_STORAGE_OK) {
        return LAUNCHCORE_PROVISION_ERR_STORAGE;
    }
    launchcore_provision_info_t stored;
    status = launchcore_provision_info(&stored);
    if (status != LAUNCHCORE_PROVISION_OK || stored.sequence != header.sequence || stored.blob_size != blob_len) {
        return LAUNCHCORE_PROVISION_ERR_STORAGE;
    }
    return LAUNCHCORE_PROVISION_OK;
}
