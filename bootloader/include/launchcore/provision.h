#pragma once

/*
 * Device provisioning record (docs/provisioning.md).
 *
 * A provisioning blob carries per-device secrets and settings (for example the
 * vehicle's SEDSnet end-to-end key, a device name, a configuration blob) as
 * tagged entries. The flash tool sends it over LCRP (PROV_BEGIN/DATA/COMMIT);
 * the bootloader checks its signature (signing builds), its device binding and
 * its sequence number, and stores it in the board's provisioning region in
 * internal flash (layout provision_base/provision_size), apart from the slots,
 * metadata and persistent store. Internal flash is erased by an RDP level 1->0
 * regression, so the secrets go with it. LCRP has no command that reads the
 * record back; PROV_STATUS reports only its sequence and SHA-256.
 *
 * Blob layout (little endian):
 *
 *   launchcore_provision_header_t (64 bytes)
 *   entries: { u16 tag, u16 length, u8 data[length], zero padding to 4 bytes }
 *   u8 signature[64]   Ed25519 over "LCSIG-PROV-V1" || all preceding bytes;
 *                      all zero in unsigned (no-sign) blobs
 *
 * Stored record: launchcore_provision_record_t (16 bytes) then the blob,
 * padded to LAUNCHCORE_PROVISION_WRITE_ALIGN.
 *
 * The application reads entries with launchcore_provision_get() (bootloader
 * and application; provision.c). Storing is bootloader only
 * (provision_install.c).
 */

#include "launchcore/config.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LAUNCHCORE_PROVISION_MAGIC 0x5650434Cu        /* "LCPV" */
#define LAUNCHCORE_PROVISION_FORMAT_VERSION 1u
#define LAUNCHCORE_PROVISION_HEADER_SIZE 64u
#define LAUNCHCORE_PROVISION_SIGNATURE_SIZE 64u
#define LAUNCHCORE_PROVISION_MIN_SIZE (LAUNCHCORE_PROVISION_HEADER_SIZE + LAUNCHCORE_PROVISION_SIGNATURE_SIZE)
#define LAUNCHCORE_PROVISION_FLAG_SIGNED 1u
#define LAUNCHCORE_PROVISION_RECORD_MAGIC 0x5250434Cu /* "LCPR" */
#define LAUNCHCORE_PROVISION_UID_SIZE 16u
/* Room in front of a blob for the signature domain (see
 * launchcore_provision_install). */
#define LAUNCHCORE_PROVISION_PREFIX 16u
/* Stored records are padded to this many bytes, a multiple of every flash
 * program unit LaunchCore supports (STM32H7: 32-byte flash word). */
#ifndef LAUNCHCORE_PROVISION_WRITE_ALIGN
#define LAUNCHCORE_PROVISION_WRITE_ALIGN 32u
#endif

/* Well-known tags; 0x8000..0xFFFE are free for boards. 0 and 0xFFFF are
 * invalid. */
enum {
    LAUNCHCORE_PROVISION_TAG_DEVICE_NAME = 0x0001u,  /* UTF-8 */
    LAUNCHCORE_PROVISION_TAG_E2E_KEY = 0x0002u,      /* 32-byte end-to-end key */
    LAUNCHCORE_PROVISION_TAG_E2E_KEY_ID = 0x0003u,   /* u32, little endian */
    LAUNCHCORE_PROVISION_TAG_BOARD_CONFIG = 0x0004u, /* opaque */
    LAUNCHCORE_PROVISION_TAG_VEHICLE_ID = 0x0005u,   /* UTF-8 */
    LAUNCHCORE_PROVISION_TAG_BOARD_FIRST = 0x8000u,
};

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t header_size;
    uint32_t total_size;     /* header + entries + signature */
    uint32_t sequence;       /* >= 1; a board refuses a lower one than it holds */
    uint32_t key_id;         /* signing key id; 0 when unsigned */
    uint16_t entry_count;
    uint16_t flags;          /* LAUNCHCORE_PROVISION_FLAG_* */
    uint8_t device_uid[LAUNCHCORE_PROVISION_UID_SIZE]; /* all zero: any device */
    uint8_t reserved[24];    /* zero */
} launchcore_provision_header_t;

typedef struct __attribute__((packed)) {
    uint32_t magic;          /* LAUNCHCORE_PROVISION_RECORD_MAGIC */
    uint32_t blob_size;
    uint32_t blob_crc32;
    uint32_t record_crc32;   /* CRC-32 of the 12 bytes above */
} launchcore_provision_record_t;

typedef enum {
    LAUNCHCORE_PROVISION_OK = 0,
    LAUNCHCORE_PROVISION_ERR_NONE,        /* not provisioned (region blank) */
    LAUNCHCORE_PROVISION_ERR_CORRUPT,     /* record present but its CRC fails */
    LAUNCHCORE_PROVISION_ERR_FORMAT,      /* malformed blob */
    LAUNCHCORE_PROVISION_ERR_STORAGE,
    LAUNCHCORE_PROVISION_ERR_NOT_FOUND,   /* no entry with that tag */
    LAUNCHCORE_PROVISION_ERR_TOO_SMALL,   /* output buffer too small */
    LAUNCHCORE_PROVISION_ERR_SIGNATURE,   /* missing/invalid signature, or signed on a no-sign build */
    LAUNCHCORE_PROVISION_ERR_DEVICE,      /* bound to another device */
    LAUNCHCORE_PROVISION_ERR_ROLLBACK,    /* sequence not newer than the stored record */
    LAUNCHCORE_PROVISION_ERR_UNSUPPORTED, /* the layout has no provisioning region */
} launchcore_provision_status_t;

typedef struct {
    uint32_t sequence;
    uint32_t blob_size;
    uint32_t key_id;
    uint16_t entry_count;
    uint16_t flags;
    uint8_t device_uid[LAUNCHCORE_PROVISION_UID_SIZE];
    uint8_t sha256[32];      /* SHA-256 of the whole blob (signature included) */
} launchcore_provision_info_t;

/* Structure check of a blob in RAM: magic, version, sizes, entries ending
 * exactly at the signature, tags valid and not repeated, reserved bytes zero.
 * Copies the header to *header when not NULL. */
launchcore_provision_status_t launchcore_provision_check_blob(const uint8_t *blob, size_t len,
    launchcore_provision_header_t *header);

/* The stored record: OK with *info filled, ERR_NONE when nothing is stored,
 * ERR_CORRUPT when the record fails its checks, ERR_UNSUPPORTED without a
 * provisioning region. info may be NULL. Reads through the storage driver. */
launchcore_provision_status_t launchcore_provision_info(launchcore_provision_info_t *info);

/* Copies the entry `tag` of the stored record into out (out_size bytes) and
 * its length to *out_len. ERR_TOO_SMALL leaves out untouched but sets
 * *out_len. The record is validated (CRC) on every call. Wipe secrets from
 * RAM when done with them. */
launchcore_provision_status_t launchcore_provision_get(uint16_t tag, void *out, size_t out_size, size_t *out_len);

/* Board hook: the MCU's unique id, zero padded to 16 bytes (STM32: the 96-bit
 * UID). Return false when the board does not provide one; blobs bound to a
 * device are then refused. The weak default returns false. */
bool launchcore_platform_device_uid(uint8_t uid[LAUNCHCORE_PROVISION_UID_SIZE]);

/* Bootloader only (provision_install.c): authenticate and store a blob.
 * buffer holds LAUNCHCORE_PROVISION_PREFIX scratch bytes, then the blob
 * (blob_len bytes), then at least LAUNCHCORE_PROVISION_WRITE_ALIGN spare
 * bytes; the function overwrites the scratch and spare bytes. Checks, in
 * order: structure, signature policy (Ed25519 by a built-in key, or unsigned
 * on a no-sign build), device binding, sequence (newer than the stored
 * record; resending the stored blob is accepted without a write). Then
 * erases the provisioning region, writes and reads back the record. */
launchcore_provision_status_t launchcore_provision_install(uint8_t *buffer, size_t blob_len);
