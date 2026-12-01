/*
 * Signature policy without cryptography (docs/security_model.md): the build's
 * signing mode, signed-message layouts and the flags-only image check. Linked
 * by the bootloader and the application. The checks that verify signatures
 * are in signing_auth.c (bootloader only).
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
#if LAUNCHCORE_SIGNING
    if ((header->image_flags & LAUNCHCORE_IMAGE_FLAG_SIGNED) == 0u) return LAUNCHCORE_IMAGE_ERR_UNSIGNED;
    if ((header->image_flags & LAUNCHCORE_IMAGE_FLAG_NOSIGN) != 0u || header->signature_key_id == 0u) {
        return LAUNCHCORE_IMAGE_ERR_SIGNATURE;
    }
#endif
    /* No-sign builds run signed (flight) and unsigned images alike; they hold
     * no keys, so a signature is carried but not checked. */
    return LAUNCHCORE_IMAGE_OK;
}

bool launchcore_bootloader_signature_size_ok(uint32_t signature_len)
{
#if LAUNCHCORE_SIGNING
    return signature_len == LAUNCHCORE_ED25519_SIGNATURE_SIZE;
#else
    return signature_len == 0u || signature_len == LAUNCHCORE_ED25519_SIGNATURE_SIZE;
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
