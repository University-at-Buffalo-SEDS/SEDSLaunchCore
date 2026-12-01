#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LAUNCHCORE_IMAGE_MAGIC 0x4C43494Du
#define LAUNCHCORE_IMAGE_HEADER_VERSION 1u
#define LAUNCHCORE_HASH_SHA256_SIZE 32u
#define LAUNCHCORE_SIGNATURE_MAX_SIZE 64u
#ifndef LAUNCHCORE_VALIDATE_CHUNK_SIZE
#define LAUNCHCORE_VALIDATE_CHUNK_SIZE 256u
#endif

typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t block[64];
    size_t used;
} launchcore_sha256_ctx_t;

typedef enum {
    LAUNCHCORE_IMAGE_FLAG_NONE = 0u,
    LAUNCHCORE_IMAGE_FLAG_XIP = 1u << 0,
    LAUNCHCORE_IMAGE_FLAG_COPY_RAM = 1u << 1,
    /* The header carries an Ed25519 signature (signature[0..63]) by the key
     * named in signature_key_id; see docs/security_model.md. */
    LAUNCHCORE_IMAGE_FLAG_SIGNED = 1u << 2,
    LAUNCHCORE_IMAGE_FLAG_BOOTLOADER = 1u << 3,
    LAUNCHCORE_IMAGE_FLAG_APPLICATION = 1u << 4,
    /* Packaged with mkimage.py --no-sign for a no-sign (bench) bootloader.
     * A label for tools and people: a signing bootloader refuses every image
     * without LAUNCHCORE_IMAGE_FLAG_SIGNED, with or without this flag. */
    LAUNCHCORE_IMAGE_FLAG_NOSIGN = 1u << 5,
} launchcore_image_flags_t;

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t header_version;
    uint16_t header_size;
    uint32_t image_size;
    uint32_t image_crc32;
    uint8_t image_sha256[LAUNCHCORE_HASH_SHA256_SIZE];
    uint32_t version_major;
    uint32_t version_minor;
    uint32_t version_patch;
    uint32_t version_build;
    uint32_t image_flags;
    uint32_t slot_base_addr;
    uint32_t vector_table_addr;
    uint32_t load_addr;
    uint32_t entry_addr;
    uint32_t min_bootloader_version;
    /* launchcore_public_key_id() of the signing key; 0 when unsigned. */
    uint32_t signature_key_id;
    uint32_t reserved1;
    uint8_t signature[LAUNCHCORE_SIGNATURE_MAX_SIZE];
    uint32_t header_crc32;
} launchcore_image_header_t;

typedef enum {
    LAUNCHCORE_IMAGE_OK = 0,
    LAUNCHCORE_IMAGE_ERR_MAGIC,
    LAUNCHCORE_IMAGE_ERR_VERSION,
    LAUNCHCORE_IMAGE_ERR_SIZE,
    LAUNCHCORE_IMAGE_ERR_HEADER_CRC,
    LAUNCHCORE_IMAGE_ERR_IMAGE_CRC,
    LAUNCHCORE_IMAGE_ERR_IMAGE_HASH,
    LAUNCHCORE_IMAGE_ERR_VECTOR,
    LAUNCHCORE_IMAGE_ERR_STORAGE,
    /* A signing bootloader found no signature (LAUNCHCORE_IMAGE_FLAG_SIGNED clear). */
    LAUNCHCORE_IMAGE_ERR_UNSIGNED,
    /* Bad signature, unknown key id, or inconsistent signing flags. */
    LAUNCHCORE_IMAGE_ERR_SIGNATURE,
} launchcore_image_status_t;

/* Bytes of the header covered by its signature: everything before the
 * signature field (offset 0..95). */
#define LAUNCHCORE_IMAGE_SIGNED_HEADER_SIZE 96u

/* CRC-32 as zlib.crc32() computes it (IEEE 802.3: polynomial 0x04C11DB7,
 * reflected input and output, init and xor-out 0xFFFFFFFF). update() takes the
 * previous result (0 to start) and streams: update(update(0, a), b) equals
 * crc32(a || b). Backends: crc32.c (software) or crc32_stm32.c (STM32 CRC
 * unit, launchcore/crc32_stm32.h); both give identical results. */
#define LAUNCHCORE_CRC32_CHECK_VALUE 0xCBF43926u /* CRC-32 of "123456789" */
uint32_t launchcore_crc32(const void *data, size_t len);
uint32_t launchcore_crc32_update(uint32_t crc, const void *data, size_t len);
/* Checks the backend against known answers. The hardware backend compares the
 * CRC unit with the software CRC-32 on test vectors (all alignments, split
 * inputs), uses the unit only while it passes and falls back to software
 * otherwise; it also runs this once before its first use. Board self-test or
 * test commands may call it at any time. */
bool launchcore_crc32_self_test(void);
/* True when CRC-32 currently runs on the CRC unit (always false for crc32.c). */
bool launchcore_crc32_hardware_active(void);
void launchcore_sha256_init(launchcore_sha256_ctx_t *ctx);
void launchcore_sha256_update(launchcore_sha256_ctx_t *ctx, const void *data, size_t len);
/* Every backend reports failure explicitly: false means the digest is not
 * valid (its bytes are unspecified, all zero in the shipped backends) and the
 * caller must treat the data as failing validation. final always releases the
 * backend (a hardware SHA-256 lock), including on failure. */
bool launchcore_sha256_final(launchcore_sha256_ctx_t *ctx, uint8_t out[32]);
bool launchcore_sha256(const void *data, size_t len, uint8_t out[32]);
/* True for an all-zero digest. No artifact may declare one: it is the
 * failure marker of the SHA-256 backends, so headers carrying it are refused
 * before any hashing. */
bool launchcore_sha256_digest_is_blank(const uint8_t digest[32]);
uint32_t launchcore_image_header_crc(const launchcore_image_header_t *header);
launchcore_image_status_t launchcore_image_validate_header(const launchcore_image_header_t *header);
launchcore_image_status_t launchcore_image_validate(const launchcore_image_header_t *header, const void *payload);
launchcore_image_status_t launchcore_image_validate_stored(const launchcore_image_header_t *header, uint32_t payload_addr);
uint32_t launchcore_image_packed_version(const launchcore_image_header_t *header);
