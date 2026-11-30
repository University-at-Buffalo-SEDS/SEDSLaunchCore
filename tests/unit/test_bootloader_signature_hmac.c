/*
 * platform_verify_bootloader_signature from bootloader_signature_hmac.c,
 * through launchcore_bootloader_update_verify_staged(). Built twice: with
 * LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC=1 (valid HMAC accepted, anything else
 * rejected) and with the default (still fail-closed even for a valid HMAC).
 */
#include "launchcore/bootloader_update.h"
#include "launchcore/config.h"
#include "launchcore/hmac_sha256.h"
#include "launchcore/image.h"
#include "launchcore/platform.h"
#include "launchcore/storage.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define IMAGE_SIZE (LAUNCHCORE_VALIDATE_CHUNK_SIZE * 3u + 41u)
#define STAGING_ADDRESS 0x00800000u

static uint8_t test_key[32]; /* TEST ONLY, filled at run time */
static int key_available = 1;
static int key_requests;

const uint8_t *launchcore_bootloader_signing_key(size_t *key_len)
{
    key_requests++;
    *key_len = sizeof(test_key);
    return key_available ? test_key : NULL;
}

void platform_system_reset(void)
{
}

static launchcore_bootloader_update_manifest_t make_manifest(const uint8_t *image, const uint8_t *sig, uint32_t sig_len)
{
    launchcore_bootloader_update_manifest_t m;
    memset(&m, 0, sizeof(m));
    m.magic = LAUNCHCORE_BOOTLOADER_UPDATE_MAGIC;
    m.version = LAUNCHCORE_BOOTLOADER_UPDATE_VERSION;
    m.size = sizeof(m);
    m.bootloader_image_addr = STAGING_ADDRESS;
    m.bootloader_image_size = IMAGE_SIZE;
    m.bootloader_crc32 = launchcore_crc32(image, IMAGE_SIZE);
    launchcore_sha256(image, IMAGE_SIZE, m.bootloader_sha256);
    memcpy(m.bootloader_signature, sig, sig_len);
    m.bootloader_signature_size = sig_len;
    m.manifest_crc32 = launchcore_bootloader_update_manifest_crc(&m);
    return m;
}

int main(void)
{
    uint32_t seed = 0xC0FFEEu;
    for (size_t i = 0; i < sizeof(test_key); ++i) {
        seed = seed * 1103515245u + 12345u;
        test_key[i] = (uint8_t)(seed >> 16);
    }
    static uint8_t image[IMAGE_SIZE];
    for (size_t i = 0; i < sizeof(image); ++i) image[i] = (uint8_t)(i * 29u + 1u);
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_storage_driver()->write(STAGING_ADDRESS, image, sizeof(image)) == LAUNCHCORE_STORAGE_OK);

    uint8_t hash[32];
    launchcore_sha256(image, sizeof(image), hash);
    uint8_t sig[64] = {0};
    launchcore_hmac_sha256(test_key, sizeof(test_key), hash, sizeof(hash), sig);

    launchcore_bootloader_update_manifest_t m = make_manifest(image, sig, 32u);
#if LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC
    assert(platform_verify_bootloader_signature(hash, sig, 32u));
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_OK);

    /* Tampered signature, short and over-long signatures. */
    uint8_t bad[64];
    memcpy(bad, sig, sizeof(bad));
    bad[5] ^= 1u;
    m = make_manifest(image, bad, 32u);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);
    m = make_manifest(image, sig, 31u);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);
    m = make_manifest(image, sig, 64u);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);

    /* A different image under the old signature. */
    image[100] ^= 0x40u;
    assert(launchcore_storage_driver()->write(STAGING_ADDRESS + 100u, &image[100], 1u) == LAUNCHCORE_STORAGE_OK);
    m = make_manifest(image, sig, 32u);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);
    image[100] ^= 0x40u;
    assert(launchcore_storage_driver()->write(STAGING_ADDRESS + 100u, &image[100], 1u) == LAUNCHCORE_STORAGE_OK);

    /* No key: every update is rejected. */
    key_available = 0;
    m = make_manifest(image, sig, 32u);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);
    assert(key_requests > 0);
    puts("bootloader_signature_hmac (enabled) ok");
#else
    assert(!platform_verify_bootloader_signature(hash, sig, 32u));
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);
    assert(key_requests == 0);
    puts("bootloader_signature_hmac (default, fail-closed) ok");
#endif
    return 0;
}
