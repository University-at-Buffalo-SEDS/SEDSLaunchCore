/*
 * No-sign (LAUNCHCORE_SIGNING=0) bench bootloader: accepts unsigned images and
 * bundles only, refuses anything carrying a signature, so a flight image never
 * runs on a bench board by accident and the mode mismatch is visible.
 */
#include "launchcore/boot.h"
#include "launchcore/bootloader_update.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/recovery.h"
#include "launchcore/signing.h"
#include "launchcore/storage.h"
#include "launchcore/update_status.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define HEADER_SIZE 0x200u
#define PAYLOAD_SIZE 300u
#define IMAGE_SIZE (HEADER_SIZE + PAYLOAD_SIZE)

void platform_system_reset(void) {}

static void make_image(uint8_t image[IMAGE_SIZE], uint32_t flags, uint32_t key_id)
{
    uint32_t base = launchcore_slot_base(LAUNCHCORE_SLOT_A);
    memset(image, 0, IMAGE_SIZE);
    uint8_t *payload = &image[HEADER_SIZE];
    for (uint32_t i = 0; i < PAYLOAD_SIZE; ++i) payload[i] = (uint8_t)(i * 3u + 1u);
    launchcore_image_header_t h;
    memset(&h, 0, sizeof(h));
    h.magic = LAUNCHCORE_IMAGE_MAGIC;
    h.header_version = LAUNCHCORE_IMAGE_HEADER_VERSION;
    h.header_size = HEADER_SIZE;
    h.image_size = PAYLOAD_SIZE;
    h.image_crc32 = launchcore_crc32(payload, PAYLOAD_SIZE);
    assert(launchcore_sha256(payload, PAYLOAD_SIZE, h.image_sha256));
    h.version_major = 1u;
    h.image_flags = flags;
    h.slot_base_addr = base;
    h.vector_table_addr = base + HEADER_SIZE;
    h.entry_addr = base + HEADER_SIZE + 0x41u;
    h.signature_key_id = key_id;
    memset(h.signature, 0x5A, sizeof(h.signature));
    h.header_crc32 = launchcore_image_header_crc(&h);
    memcpy(image, &h, sizeof(h));
}

static launchcore_recovery_status_t install(const uint8_t *image)
{
    assert(launchcore_recovery_install_begin(IMAGE_SIZE) == LAUNCHCORE_RECOVERY_OK);
    assert(launchcore_recovery_install_write(image, IMAGE_SIZE) == LAUNCHCORE_RECOVERY_OK);
    return launchcore_recovery_install_finish();
}

int main(void)
{
    assert(launchcore_signing_mode() == LAUNCHCORE_SIGNING_MODE_NONE);
    assert(launchcore_signing_key_ids(NULL, 0u) == 0u);
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);

    uint8_t image[IMAGE_SIZE];
    launchcore_image_header_t header;
    /* Unsigned, with or without the --no-sign label: accepted and bootable. */
    make_image(image, 0u, 0u);
    assert(install(image) == LAUNCHCORE_RECOVERY_OK);
    make_image(image, LAUNCHCORE_IMAGE_FLAG_NOSIGN, 0u);
    assert(install(image) == LAUNCHCORE_RECOVERY_OK);
    (void)launchcore_metadata_read_latest(&md);
    assert(launchcore_boot_check_slot(&md, LAUNCHCORE_SLOT_A, true, &header) == LAUNCHCORE_UPDATE_REASON_NONE);

    /* Signed (flight) image: refused on install, and at boot if written
     * straight into the slot. */
    make_image(image, LAUNCHCORE_IMAGE_FLAG_SIGNED, 0x12345678u);
    assert(launchcore_image_check_signing_policy((launchcore_image_header_t *)image) ==
        LAUNCHCORE_IMAGE_ERR_SIGNING_MODE);
    assert(install(image) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);
    (void)launchcore_metadata_read_latest(&md);
    assert(md.update_reason == LAUNCHCORE_UPDATE_REASON_SIGNATURE);
    uint32_t a = launchcore_slot_base(LAUNCHCORE_SLOT_A);
    assert(launchcore_storage_driver()->erase(a, 0x1000u) == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_storage_driver()->write(a, image, IMAGE_SIZE) == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_boot_check_slot(&md, LAUNCHCORE_SLOT_A, false, &header) == LAUNCHCORE_UPDATE_REASON_SIGNATURE);

    /* Bundles: unsigned accepted, any signature refused. */
    uint8_t sha[32] = {1};
    assert(launchcore_bootloader_authenticate(sha, 2u, 100u, NULL, 0u));
    uint8_t sig[64] = {0};
    assert(!launchcore_bootloader_authenticate(sha, 2u, 100u, sig, 64u));
    assert(!launchcore_bootloader_authenticate(sha, 2u, 100u, sig, 1u));
    assert(launchcore_bootloader_signature_size_ok(0u) && !launchcore_bootloader_signature_size_ok(64u));
    puts("signing_nosign: ok");
    return 0;
}
