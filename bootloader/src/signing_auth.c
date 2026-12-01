/*
 * Signature checks (bootloader only; docs/security_model.md). LAUNCHCORE_SIGNING=1
 * builds verify Ed25519 signatures through ed25519_verify.c against the
 * bootloader's built-in public keys; LAUNCHCORE_SIGNING=0 (no-sign bench)
 * builds accept unsigned objects only.
 */
#include "launchcore/signing.h"
#include <stddef.h>
#include <string.h>

launchcore_image_status_t launchcore_image_authenticate(const launchcore_image_header_t *header)
{
    launchcore_image_status_t status = launchcore_image_check_signing_policy(header);
    if (status != LAUNCHCORE_IMAGE_OK) return status;
#if LAUNCHCORE_SIGNING
    uint8_t message[LAUNCHCORE_SIGNING_IMAGE_MESSAGE_SIZE];
    launchcore_signing_image_message(header, message);
    if (!launchcore_ed25519_verify(header->signature_key_id, header->signature, message, sizeof(message))) {
        return LAUNCHCORE_IMAGE_ERR_SIGNATURE;
    }
#endif
    return LAUNCHCORE_IMAGE_OK;
}

bool launchcore_bootloader_authenticate(const uint8_t sha256[32], uint32_t version, uint32_t size,
    const uint8_t *signature, uint32_t signature_len)
{
    if (sha256 == NULL) return false;
#if LAUNCHCORE_SIGNING
    if (signature == NULL || signature_len != LAUNCHCORE_ED25519_SIGNATURE_SIZE) return false;
    uint8_t message[LAUNCHCORE_SIGNING_BOOTLOADER_MESSAGE_SIZE];
    launchcore_signing_domain(message, LAUNCHCORE_SIGNING_DOMAIN_BOOTLOADER);
    uint8_t *p = &message[LAUNCHCORE_SIGNING_DOMAIN_SIZE];
    memcpy(p, sha256, 32u);
    p += 32;
    for (unsigned int i = 0u; i < 4u; ++i) p[i] = (uint8_t)(version >> (8u * i));
    for (unsigned int i = 0u; i < 4u; ++i) p[4u + i] = (uint8_t)(size >> (8u * i));
    return launchcore_ed25519_verify(0u, signature, message, sizeof(message));
#else
    /* No-sign: unsigned and signed (not checked) bundles alike. */
    (void)version;
    (void)size;
    (void)signature;
    return launchcore_bootloader_signature_size_ok(signature_len);
#endif
}

