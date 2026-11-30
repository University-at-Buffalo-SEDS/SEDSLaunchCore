/*
 * Every launchcore_sha256_init in the core is paired with a final, including
 * on storage errors and CRC mismatches, so a hardware SHA-256 backend always
 * releases its lock. Built with sha256_stm32_hal.c on the fake HAL.
 */
#include "fake_stm32_hal.h"
#include "launchcore/bootloader_update.h"
#include "launchcore/image.h"
#include "launchcore/storage.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define STAGING 0x00800000u
#define SLOT 0x00100000u
#define SIZE (LAUNCHCORE_VALIDATE_CHUNK_SIZE * 3u + 5u)

static int lock_depth, lock_calls;
void launchcore_sha256_lock(void)
{
    assert(lock_depth == 0);
    lock_depth++;
    lock_calls++;
}
void launchcore_sha256_unlock(void)
{
    assert(lock_depth == 1);
    lock_depth--;
}

void platform_system_reset(void) {}
bool platform_verify_bootloader_signature(const uint8_t hash[32], const uint8_t *signature, uint32_t signature_len)
{
    (void)hash;
    (void)signature;
    return signature_len == 1u;
}

static int reads_before_failure = -1; /* -1: never fail */
static launchcore_storage_status_t failing_read(uint32_t addr, void *data, uint32_t len)
{
    if (reads_before_failure == 0) return LAUNCHCORE_STORAGE_ERR_READ;
    if (reads_before_failure > 0) reads_before_failure--;
    return launchcore_storage_mock_driver.read(addr, data, len);
}

static void expect_released(int digests)
{
    assert(lock_depth == 0);
    assert(lock_calls == digests);
}

int main(void)
{
    static uint8_t image[SIZE];
    for (size_t i = 0; i < sizeof(image); ++i) image[i] = (uint8_t)(i ^ 0x5Au);
    launchcore_storage_driver_t driver = launchcore_storage_mock_driver;
    driver.read = failing_read;
    launchcore_storage_set_driver(&driver);
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
    assert(driver.write(STAGING, image, sizeof(image)) == LAUNCHCORE_STORAGE_OK);
    assert(driver.write(SLOT, image, sizeof(image)) == LAUNCHCORE_STORAGE_OK);
    fake_hash_reset();
    int digests = 0;

    launchcore_bootloader_update_manifest_t m;
    memset(&m, 0, sizeof(m));
    m.magic = LAUNCHCORE_BOOTLOADER_UPDATE_MAGIC;
    m.version = LAUNCHCORE_BOOTLOADER_UPDATE_VERSION;
    m.size = sizeof(m);
    m.bootloader_image_addr = STAGING;
    m.bootloader_image_size = SIZE;
    m.bootloader_crc32 = launchcore_crc32(image, SIZE);
    launchcore_sha256(image, SIZE, m.bootloader_sha256);
    digests++;
    m.bootloader_signature_size = 1u;
    m.manifest_crc32 = launchcore_bootloader_update_manifest_crc(&m);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_OK);
    expect_released(++digests);

    reads_before_failure = 1;
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_STORAGE);
    expect_released(++digests);
    reads_before_failure = -1;

    m.bootloader_crc32 ^= 1u;
    m.manifest_crc32 = launchcore_bootloader_update_manifest_crc(&m);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_BOOTLOADER_CRC);
    expect_released(++digests);

    launchcore_image_header_t h;
    memset(&h, 0, sizeof(h));
    h.magic = LAUNCHCORE_IMAGE_MAGIC;
    h.header_version = LAUNCHCORE_IMAGE_HEADER_VERSION;
    h.header_size = sizeof(h);
    h.image_size = SIZE;
    h.image_crc32 = launchcore_crc32(image, SIZE);
    launchcore_sha256(image, SIZE, h.image_sha256);
    digests++;
    h.slot_base_addr = SLOT - sizeof(h);
    h.vector_table_addr = SLOT;
    h.entry_addr = SLOT + 0x101u;
    h.header_crc32 = launchcore_image_header_crc(&h);
    assert(launchcore_image_validate_stored(&h, SLOT) == LAUNCHCORE_IMAGE_OK);
    expect_released(++digests);

    reads_before_failure = 2;
    assert(launchcore_image_validate_stored(&h, SLOT) == LAUNCHCORE_IMAGE_ERR_STORAGE);
    expect_released(++digests);
    reads_before_failure = -1;

    h.image_crc32 ^= 1u;
    h.header_crc32 = launchcore_image_header_crc(&h);
    assert(launchcore_image_validate_stored(&h, SLOT) == LAUNCHCORE_IMAGE_ERR_IMAGE_CRC);
    expect_released(++digests);

    assert(fake_hash.calls_while_idle == 0u);
    puts("sha256_context_release ok");
    return 0;
}
