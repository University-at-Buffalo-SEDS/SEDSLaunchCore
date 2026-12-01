/*
 * Signature policy: which images, bootloader bundles and provisioning records
 * a build accepts (docs/security_model.md). LAUNCHCORE_SIGNING=1 builds
 * verify Ed25519 signatures through ed25519_verify.c; LAUNCHCORE_SIGNING=0
 * (no-sign bench) builds accept unsigned objects only.
 */
#include "launchcore/signing.h"
#include <stddef.h>
#include <string.h>

_Static_assert(offsetof(launchcore_image_header_t, signature) == LAUNCHCORE_IMAGE_SIGNED_HEADER_SIZE,
    "the signed part of the image header is everything before the signature");
_Static_assert(sizeof(((launchcore_image_header_t *)0)->signature) == LAUNCHCORE_ED25519_SIGNATURE_SIZE,
    "the image header signature field holds one Ed25519 signature");

/* Visible in the bootloader binary (`strings`), and read by
 * launchcore_signing_mode() so the linker keeps it. */
#if LAUNCHCORE_SIGNING
const char launchcore_signing_marker[] = "LAUNCHCORE-SIGNING-ED25519";
#else
const char launchcore_signing_marker[] = "LAUNCHCORE-NO-SIGN-BENCH-BUILD";
#endif

uint8_t launchcore_signing_mode(void)
{
    (void)*(volatile const char *)launchcore_signing_marker;
    return LAUNCHCORE_SIGNING ? LAUNCHCORE_SIGNING_MODE_ED25519 : LAUNCHCORE_SIGNING_MODE_NONE;
}

void launchcore_signing_domain(uint8_t out[LAUNCHCORE_SIGNING_DOMAIN_SIZE], const char *domain)
{
    size_t len = strlen(domain);
    if (len > LAUNCHCORE_SIGNING_DOMAIN_SIZE) len = LAUNCHCORE_SIGNING_DOMAIN_SIZE;
    memset(out, 0, LAUNCHCORE_SIGNING_DOMAIN_SIZE);
    memcpy(out, domain, len);
}

void launchcore_signing_image_message(const launchcore_image_header_t *header,
    uint8_t out[LAUNCHCORE_SIGNING_IMAGE_MESSAGE_SIZE])
{
    launchcore_signing_domain(out, LAUNCHCORE_SIGNING_DOMAIN_IMAGE);
    memcpy(&out[LAUNCHCORE_SIGNING_DOMAIN_SIZE], header, LAUNCHCORE_IMAGE_SIGNED_HEADER_SIZE);
}

launchcore_image_status_t launchcore_image_check_signing_policy(const launchcore_image_header_t *header)
{
    if (header == NULL) return LAUNCHCORE_IMAGE_ERR_MAGIC;
    bool signed_image = (header->image_flags & LAUNCHCORE_IMAGE_FLAG_SIGNED) != 0u;
#if LAUNCHCORE_SIGNING
    if (!signed_image) return LAUNCHCORE_IMAGE_ERR_UNSIGNED;
    if ((header->image_flags & LAUNCHCORE_IMAGE_FLAG_NOSIGN) != 0u || header->signature_key_id == 0u) {
        return LAUNCHCORE_IMAGE_ERR_SIGNATURE;
    }
#else
    if (signed_image) return LAUNCHCORE_IMAGE_ERR_SIGNING_MODE;
#endif
    return LAUNCHCORE_IMAGE_OK;
}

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
    (void)version;
    (void)size;
    (void)signature;
    return signature_len == 0u;
#endif
}

#if !LAUNCHCORE_SIGNING
size_t launchcore_signing_key_ids(uint32_t *ids, size_t max)
{
    (void)ids;
    (void)max;
    return 0u;
}
#endif
