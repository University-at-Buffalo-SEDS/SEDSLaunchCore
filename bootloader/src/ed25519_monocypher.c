/*
 * Default Ed25519 verification backend (LAUNCHCORE_ED25519_BACKEND=monocypher):
 * Monocypher's RFC 8032 crypto_ed25519_check() (third_party/monocypher,
 * BSD-2-Clause/CC0), which rejects non-canonical signatures. Fast; about
 * 11 KiB of flash.
 */
#include "launchcore/signing.h"
#include "monocypher-ed25519.h"

#if !LAUNCHCORE_SIGNING
#error "ed25519_monocypher.c is for LAUNCHCORE_SIGNING=1 builds"
#endif

bool launchcore_ed25519_check_one(const uint8_t signature[64], const uint8_t public_key[32],
    const uint8_t *message, size_t message_len)
{
    return crypto_ed25519_check(signature, public_key, message, message_len) == 0;
}
