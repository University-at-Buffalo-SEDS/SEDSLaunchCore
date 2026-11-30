#include "launchcore/hmac_sha256.h"

#include "launchcore/image.h"

#include <string.h>

#define SHA256_BLOCK_SIZE 64u

/* Clears key-derived buffers; the volatile pointer keeps the stores. */
static void wipe(void *p, size_t len)
{
    volatile uint8_t *bytes = (volatile uint8_t *)p;
    while (len-- != 0u) *bytes++ = 0u;
}

bool launchcore_hmac_sha256(const uint8_t *key, size_t key_len, const void *msg, size_t msg_len,
                            uint8_t out[LAUNCHCORE_HMAC_SHA256_SIZE])
{
    uint8_t k0[SHA256_BLOCK_SIZE];
    uint8_t pad[SHA256_BLOCK_SIZE];
    uint8_t inner[LAUNCHCORE_HMAC_SHA256_SIZE];
    launchcore_sha256_ctx_t ctx;

    bool ok = true;
    memset(k0, 0, sizeof(k0));
    if (key_len > SHA256_BLOCK_SIZE) {
        ok = launchcore_sha256(key, key_len, k0);
    } else if (key_len != 0u) {
        memcpy(k0, key, key_len);
    }

    for (size_t i = 0; i < sizeof(pad); ++i) pad[i] = (uint8_t)(k0[i] ^ 0x36u);
    launchcore_sha256_init(&ctx);
    launchcore_sha256_update(&ctx, pad, sizeof(pad));
    launchcore_sha256_update(&ctx, msg, msg_len);
    ok = launchcore_sha256_final(&ctx, inner) && ok;

    for (size_t i = 0; i < sizeof(pad); ++i) pad[i] = (uint8_t)(k0[i] ^ 0x5Cu);
    launchcore_sha256_init(&ctx);
    launchcore_sha256_update(&ctx, pad, sizeof(pad));
    launchcore_sha256_update(&ctx, inner, sizeof(inner));
    ok = launchcore_sha256_final(&ctx, out) && ok;
    if (!ok) memset(out, 0, LAUNCHCORE_HMAC_SHA256_SIZE);

    wipe(k0, sizeof(k0));
    wipe(pad, sizeof(pad));
    wipe(inner, sizeof(inner));
    wipe(&ctx, sizeof(ctx));
    return ok;
}

bool launchcore_ct_equal(const void *a, const void *b, size_t len)
{
    const volatile uint8_t *pa = (const volatile uint8_t *)a;
    const volatile uint8_t *pb = (const volatile uint8_t *)b;
    uint8_t diff = 0u;
    for (size_t i = 0; i < len; ++i) diff |= (uint8_t)(pa[i] ^ pb[i]);
    return diff == 0u;
}

static bool all_bytes(const uint8_t *p, size_t len, uint8_t value)
{
    uint8_t diff = 0u;
    for (size_t i = 0; i < len; ++i) diff |= (uint8_t)(p[i] ^ value);
    return diff == 0u;
}

bool launchcore_verify_bootloader_signature_hmac(const uint8_t hash[32], const uint8_t *signature,
                                                 uint32_t signature_len, const uint8_t *key,
                                                 size_t key_len)
{
    if (hash == NULL || signature == NULL || key == NULL ||
        signature_len != LAUNCHCORE_HMAC_SHA256_SIZE ||
        key_len < LAUNCHCORE_HMAC_SHA256_MIN_KEY_SIZE ||
        all_bytes(key, key_len, 0x00u) || all_bytes(key, key_len, 0xFFu)) {
        return false;
    }
    uint8_t expected[LAUNCHCORE_HMAC_SHA256_SIZE];
    bool ok = launchcore_hmac_sha256(key, key_len, hash, 32u, expected) &&
              !all_bytes(hash, 32u, 0x00u) &&
              !all_bytes(expected, sizeof(expected), 0x00u) &&
              launchcore_ct_equal(expected, signature, sizeof(expected));
    wipe(expected, sizeof(expected));
    return ok;
}
