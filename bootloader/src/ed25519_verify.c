/*
 * Ed25519 verification against the bootloader's built-in public keys
 * (LAUNCHCORE_SIGNING=1). Uses Monocypher's RFC 8032 crypto_ed25519_check()
 * (third_party/monocypher, BSD-2-Clause/CC0), which rejects non-canonical
 * signatures. Verification handles public data only; no secret is stored on
 * the device.
 */
#include "launchcore/signing.h"
#include "monocypher-ed25519.h"
#include <string.h>

#if !LAUNCHCORE_SIGNING
#error "ed25519_verify.c is for LAUNCHCORE_SIGNING=1 builds; leave it out of no-sign builds"
#endif

static bool key_is_blank(const uint8_t key[LAUNCHCORE_ED25519_PUBLIC_KEY_SIZE])
{
    uint8_t all_or = 0u;
    uint8_t all_and = 0xFFu;
    for (size_t i = 0u; i < LAUNCHCORE_ED25519_PUBLIC_KEY_SIZE; ++i) {
        all_or |= key[i];
        all_and &= key[i];
    }
    return all_or == 0u || all_and == 0xFFu; /* erased flash / OTP */
}

uint32_t launchcore_public_key_id(const uint8_t key[LAUNCHCORE_ED25519_PUBLIC_KEY_SIZE])
{
    uint8_t digest[32];
    if (!launchcore_sha256(key, LAUNCHCORE_ED25519_PUBLIC_KEY_SIZE, digest)) return 0u;
    return (uint32_t)digest[0] | ((uint32_t)digest[1] << 8) | ((uint32_t)digest[2] << 16) |
        ((uint32_t)digest[3] << 24);
}

static const launchcore_public_key_t *keys(size_t *count)
{
    size_t n = 0u;
    const launchcore_public_key_t *table = launchcore_signing_public_keys(&n);
    if (table == NULL) n = 0u;
    if (n > LAUNCHCORE_SIGNING_MAX_KEYS) n = LAUNCHCORE_SIGNING_MAX_KEYS;
    *count = n;
    return table;
}

size_t launchcore_signing_key_ids(uint32_t *ids, size_t max)
{
    size_t count;
    const launchcore_public_key_t *table = keys(&count);
    for (size_t i = 0u; i < count && i < max && ids != NULL; ++i) ids[i] = launchcore_public_key_id(table[i].key);
    return count;
}

bool launchcore_ed25519_verify(uint32_t key_id, const uint8_t signature[LAUNCHCORE_ED25519_SIGNATURE_SIZE],
    const uint8_t *message, size_t message_len)
{
    if (signature == NULL || (message == NULL && message_len != 0u)) return false;
    size_t count;
    const launchcore_public_key_t *table = keys(&count);
    for (size_t i = 0u; i < count; ++i) {
        const uint8_t *key = table[i].key;
        if (key_is_blank(key)) continue;
        if (key_id != 0u) {
            uint32_t id = launchcore_public_key_id(key);
            if (id == 0u || id != key_id) continue;
        }
        if (crypto_ed25519_check(signature, key, message, message_len) == 0) return true;
    }
    return false;
}
