/*
 * Opt-in platform_verify_bootloader_signature: HMAC-SHA256 over the staged
 * bootloader's SHA-256 with the key from launchcore_bootloader_signing_key().
 * Compiled with LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC=1 this strong definition
 * replaces the fail-closed weak default in bootloader_update.c (remove any
 * platform_verify_bootloader_signature from the board's platform.c). With the
 * default 0 the file is empty and bootloader updates stay fail-closed.
 */
#include "launchcore/config.h"

#if LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC
#include "launchcore/hmac_sha256.h"
#include "launchcore/platform.h"

bool platform_verify_bootloader_signature(const uint8_t hash[32], const uint8_t *signature, uint32_t signature_len)
{
    size_t key_len = 0u;
    const uint8_t *key = launchcore_bootloader_signing_key(&key_len);
    return launchcore_verify_bootloader_signature_hmac(hash, signature, signature_len, key, key_len);
}
#else
typedef int launchcore_bootloader_signature_hmac_disabled;
#endif
