/*
 * Provisioning record: structure checks and reading (bootloader and
 * application). See launchcore/provision.h and docs/provisioning.md.
 */
#include "launchcore/provision.h"
#include "launchcore/image.h"
#include "launchcore/storage.h"
#include <string.h>

_Static_assert(sizeof(launchcore_provision_header_t) == LAUNCHCORE_PROVISION_HEADER_SIZE,
    "provisioning header is 64 bytes");
_Static_assert(sizeof(launchcore_provision_record_t) == LAUNCHCORE_PROVISION_PREFIX,
    "the stored record header fits the blob prefix");

__attribute__((weak)) bool launchcore_platform_device_uid(uint8_t uid[LAUNCHCORE_PROVISION_UID_SIZE])
{
    (void)uid;
    return false;
}

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

launchcore_provision_status_t launchcore_provision_check_blob(const uint8_t *blob, size_t len,
    launchcore_provision_header_t *header)
{
    launchcore_provision_header_t h;
    if (blob == NULL || len < LAUNCHCORE_PROVISION_MIN_SIZE || len > LAUNCHCORE_PROVISION_MAX_SIZE) {
        return LAUNCHCORE_PROVISION_ERR_FORMAT;
    }
    memcpy(&h, blob, sizeof(h));
    if (h.magic != LAUNCHCORE_PROVISION_MAGIC || h.version != LAUNCHCORE_PROVISION_FORMAT_VERSION ||
        h.header_size != LAUNCHCORE_PROVISION_HEADER_SIZE || h.total_size != len || h.sequence == 0u ||
        (h.flags & ~LAUNCHCORE_PROVISION_FLAG_SIGNED) != 0u) {
        return LAUNCHCORE_PROVISION_ERR_FORMAT;
    }
    for (size_t i = 0; i < sizeof(h.reserved); ++i) {
        if (h.reserved[i] != 0u) return LAUNCHCORE_PROVISION_ERR_FORMAT;
    }
    size_t offset = LAUNCHCORE_PROVISION_HEADER_SIZE;
    size_t end = len - LAUNCHCORE_PROVISION_SIGNATURE_SIZE;
    uint16_t seen[LAUNCHCORE_PROVISION_MAX_SIZE / 4u];
    for (uint16_t n = 0; n < h.entry_count; ++n) {
        if (end - offset < 4u) return LAUNCHCORE_PROVISION_ERR_FORMAT;
        uint16_t tag = get_le16(&blob[offset]);
        uint16_t length = get_le16(&blob[offset + 2u]);
        offset += 4u;
        size_t padded = ((size_t)length + 3u) & ~(size_t)3u;
        if (tag == 0u || tag == 0xFFFFu || padded > end - offset) return LAUNCHCORE_PROVISION_ERR_FORMAT;
        for (uint16_t k = 0; k < n; ++k) {
            if (seen[k] == tag) return LAUNCHCORE_PROVISION_ERR_FORMAT;
        }
        seen[n] = tag;
        for (size_t pad = length; pad < padded; ++pad) {
            if (blob[offset + pad] != 0u) return LAUNCHCORE_PROVISION_ERR_FORMAT;
        }
        offset += padded;
    }
    if (offset != end) return LAUNCHCORE_PROVISION_ERR_FORMAT;
    if (header != NULL) *header = h;
    return LAUNCHCORE_PROVISION_OK;
}

static const launchcore_storage_layout_t *provision_layout(void)
{
    const launchcore_storage_driver_t *driver = launchcore_storage_driver();
    const launchcore_storage_layout_t *layout = driver != NULL && driver->layout != NULL ? driver->layout() : NULL;
    if (layout == NULL || layout->provision_size <= sizeof(launchcore_provision_record_t)) return NULL;
    return layout;
}

/* Validates the stored record; fills *record and, when info is given, the
 * header fields and SHA-256. */
static launchcore_provision_status_t load_record(launchcore_provision_record_t *record,
    launchcore_provision_header_t *header, uint8_t sha256[32])
{
    const launchcore_storage_layout_t *layout = provision_layout();
    if (layout == NULL) return LAUNCHCORE_PROVISION_ERR_UNSUPPORTED;
    const launchcore_storage_driver_t *storage = launchcore_storage_driver();
    if (storage->read(layout->provision_base, record, sizeof(*record)) != LAUNCHCORE_STORAGE_OK) {
        return LAUNCHCORE_PROVISION_ERR_STORAGE;
    }
    const uint8_t *raw = (const uint8_t *)record;
    bool blank = true;
    for (size_t i = 0; i < sizeof(*record); ++i) blank = blank && raw[i] == 0xFFu;
    if (blank) return LAUNCHCORE_PROVISION_ERR_NONE;
    if (record->magic != LAUNCHCORE_PROVISION_RECORD_MAGIC ||
        record->record_crc32 != launchcore_crc32(record, offsetof(launchcore_provision_record_t, record_crc32)) ||
        record->blob_size < LAUNCHCORE_PROVISION_MIN_SIZE || record->blob_size > LAUNCHCORE_PROVISION_MAX_SIZE ||
        record->blob_size > layout->provision_size - sizeof(*record)) {
        return LAUNCHCORE_PROVISION_ERR_CORRUPT;
    }
    uint8_t chunk[64];
    uint32_t crc = 0u;
    uint32_t address = layout->provision_base + (uint32_t)sizeof(*record);
    uint32_t remaining = record->blob_size;
    launchcore_sha256_ctx_t ctx;
    if (sha256 != NULL) launchcore_sha256_init(&ctx);
    bool first = true;
    while (remaining > 0u) {
        uint32_t n = remaining < sizeof(chunk) ? remaining : (uint32_t)sizeof(chunk);
        if (storage->read(address, chunk, n) != LAUNCHCORE_STORAGE_OK) {
            if (sha256 != NULL) (void)launchcore_sha256_final(&ctx, sha256);
            return LAUNCHCORE_PROVISION_ERR_STORAGE;
        }
        if (first) {
            memcpy(header, chunk, sizeof(*header)); /* chunk is the header size */
            first = false;
        }
        crc = launchcore_crc32_update(crc, chunk, n);
        if (sha256 != NULL) launchcore_sha256_update(&ctx, chunk, n);
        address += n;
        remaining -= n;
    }
    bool hashed = sha256 == NULL || launchcore_sha256_final(&ctx, sha256);
    if (crc != record->blob_crc32 || header->magic != LAUNCHCORE_PROVISION_MAGIC ||
        header->total_size != record->blob_size) {
        return LAUNCHCORE_PROVISION_ERR_CORRUPT;
    }
    return hashed ? LAUNCHCORE_PROVISION_OK : LAUNCHCORE_PROVISION_ERR_STORAGE;
}

launchcore_provision_status_t launchcore_provision_info(launchcore_provision_info_t *info)
{
    launchcore_provision_record_t record;
    launchcore_provision_header_t header;
    uint8_t sha256[32];
    launchcore_provision_status_t status = load_record(&record, &header, info != NULL ? sha256 : NULL);
    if (status != LAUNCHCORE_PROVISION_OK || info == NULL) return status;
    memset(info, 0, sizeof(*info));
    info->sequence = header.sequence;
    info->blob_size = record.blob_size;
    info->key_id = header.key_id;
    info->entry_count = header.entry_count;
    info->flags = header.flags;
    memcpy(info->device_uid, header.device_uid, sizeof(info->device_uid));
    memcpy(info->sha256, sha256, sizeof(info->sha256));
    return LAUNCHCORE_PROVISION_OK;
}

launchcore_provision_status_t launchcore_provision_get(uint16_t tag, void *out, size_t out_size, size_t *out_len)
{
    launchcore_provision_record_t record;
    launchcore_provision_header_t header;
    launchcore_provision_status_t status = load_record(&record, &header, NULL);
    if (status != LAUNCHCORE_PROVISION_OK) return status;
    const launchcore_storage_driver_t *storage = launchcore_storage_driver();
    uint32_t blob = provision_layout()->provision_base + (uint32_t)sizeof(record);
    uint32_t offset = LAUNCHCORE_PROVISION_HEADER_SIZE;
    uint32_t end = record.blob_size - LAUNCHCORE_PROVISION_SIGNATURE_SIZE;
    for (uint16_t n = 0; n < header.entry_count; ++n) {
        uint8_t entry[4];
        if (end - offset < 4u) return LAUNCHCORE_PROVISION_ERR_CORRUPT;
        if (storage->read(blob + offset, entry, sizeof(entry)) != LAUNCHCORE_STORAGE_OK) {
            return LAUNCHCORE_PROVISION_ERR_STORAGE;
        }
        uint16_t entry_tag = get_le16(entry);
        uint16_t length = get_le16(&entry[2]);
        offset += 4u;
        if (length > end - offset) return LAUNCHCORE_PROVISION_ERR_CORRUPT;
        if (entry_tag == tag) {
            if (out_len != NULL) *out_len = length;
            if (length > out_size || (out == NULL && length != 0u)) return LAUNCHCORE_PROVISION_ERR_TOO_SMALL;
            if (length != 0u && storage->read(blob + offset, out, length) != LAUNCHCORE_STORAGE_OK) {
                return LAUNCHCORE_PROVISION_ERR_STORAGE;
            }
            return LAUNCHCORE_PROVISION_OK;
        }
        offset += ((uint32_t)length + 3u) & ~3u;
    }
    return LAUNCHCORE_PROVISION_ERR_NOT_FOUND;
}
