/*
 * Provisioning records (provision.c, provision_install.c) on the host mock
 * storage, built twice: against the no-sign core and against the signing core
 * (LAUNCHCORE_SIGNING=1, throwaway test key).
 */
#include "launchcore/provision.h"
#include "launchcore/image.h"
#include "launchcore/signing.h"
#include "launchcore/storage.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#if LAUNCHCORE_SIGNING
#include "monocypher-ed25519.h"
#endif

static uint8_t device_uid[16];
static bool have_uid;

bool launchcore_platform_device_uid(uint8_t uid[16])
{
    if (have_uid) memcpy(uid, device_uid, 16);
    return have_uid;
}

#if LAUNCHCORE_SIGNING
static uint8_t sk_trusted[64], pk_trusted[32], sk_rogue[64], pk_rogue[32];
static launchcore_public_key_t table[1];

const launchcore_public_key_t *launchcore_signing_public_keys(size_t *count)
{
    *count = 1u;
    return table;
}
#endif

typedef struct {
    uint16_t tag;
    const void *data;
    uint16_t len;
} entry_t;

/* Builds a blob after a 16-byte prefix in buf; returns the blob length.
 * signer: 0 unsigned, 1 trusted key, 2 rogue key. */
static size_t build(uint8_t *buf, uint32_t sequence, const entry_t *entries, size_t count, const uint8_t *uid,
    int signer)
{
    uint8_t *blob = &buf[LAUNCHCORE_PROVISION_PREFIX];
    memset(buf, 0, LAUNCHCORE_PROVISION_PREFIX + LAUNCHCORE_PROVISION_MAX_SIZE + LAUNCHCORE_PROVISION_WRITE_ALIGN);
    size_t off = LAUNCHCORE_PROVISION_HEADER_SIZE;
    for (size_t i = 0; i < count; ++i) {
        blob[off] = (uint8_t)entries[i].tag;
        blob[off + 1] = (uint8_t)(entries[i].tag >> 8);
        blob[off + 2] = (uint8_t)entries[i].len;
        blob[off + 3] = (uint8_t)(entries[i].len >> 8);
        memcpy(&blob[off + 4], entries[i].data, entries[i].len);
        off += 4u + ((entries[i].len + 3u) & ~3u);
    }
    size_t total = off + LAUNCHCORE_PROVISION_SIGNATURE_SIZE;
    launchcore_provision_header_t h;
    memset(&h, 0, sizeof(h));
    h.magic = LAUNCHCORE_PROVISION_MAGIC;
    h.version = LAUNCHCORE_PROVISION_FORMAT_VERSION;
    h.header_size = LAUNCHCORE_PROVISION_HEADER_SIZE;
    h.total_size = (uint32_t)total;
    h.sequence = sequence;
    h.entry_count = (uint16_t)count;
    if (uid != NULL) memcpy(h.device_uid, uid, 16);
#if LAUNCHCORE_SIGNING
    if (signer != 0) {
        const uint8_t *pk = signer == 1 ? pk_trusted : pk_rogue;
        h.flags = LAUNCHCORE_PROVISION_FLAG_SIGNED;
        h.key_id = launchcore_public_key_id(pk);
        memcpy(blob, &h, sizeof(h));
        uint8_t message[LAUNCHCORE_PROVISION_PREFIX + LAUNCHCORE_PROVISION_MAX_SIZE];
        launchcore_signing_domain(message, LAUNCHCORE_SIGNING_DOMAIN_PROVISION);
        memcpy(&message[16], blob, off);
        crypto_ed25519_sign(&blob[off], signer == 1 ? sk_trusted : sk_rogue, message, 16u + off);
        return total;
    }
#else
    if (signer != 0) {
        h.flags = LAUNCHCORE_PROVISION_FLAG_SIGNED;
        h.key_id = 0x11223344u;
        memset(&blob[off], 0x5A, 64);
    }
#endif
    memcpy(blob, &h, sizeof(h));
    return total;
}

static uint8_t buf[LAUNCHCORE_PROVISION_PREFIX + LAUNCHCORE_PROVISION_MAX_SIZE + LAUNCHCORE_PROVISION_WRITE_ALIGN];
static const uint8_t e2e_key[32] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08}; /* TEST ONLY */
static const entry_t entries[] = {
    {LAUNCHCORE_PROVISION_TAG_DEVICE_NAME, "h7-001", 6},
    {LAUNCHCORE_PROVISION_TAG_E2E_KEY, e2e_key, 32},
    {0x8001u, "x", 1},
};
#define GOOD_SIGNER (LAUNCHCORE_SIGNING ? 1 : 0)

static launchcore_provision_status_t install(uint32_t sequence, const uint8_t *uid, int signer)
{
    size_t len = build(buf, sequence, entries, 3, uid, signer);
    return launchcore_provision_install(buf, len);
}

static void test_structure(void)
{
    size_t len = build(buf, 1, entries, 3, NULL, 0);
    uint8_t *blob = &buf[LAUNCHCORE_PROVISION_PREFIX];
    launchcore_provision_header_t h;
    assert(launchcore_provision_check_blob(blob, len, &h) == LAUNCHCORE_PROVISION_OK && h.entry_count == 3u);
    assert(launchcore_provision_check_blob(blob, len - 4u, NULL) == LAUNCHCORE_PROVISION_ERR_FORMAT);
    assert(launchcore_provision_check_blob(blob, 100u, NULL) == LAUNCHCORE_PROVISION_ERR_FORMAT);
    assert(launchcore_provision_check_blob(NULL, len, NULL) == LAUNCHCORE_PROVISION_ERR_FORMAT);
    blob[64 + 4 + 6] = 1u; /* non-zero padding after "h7-001" */
    assert(launchcore_provision_check_blob(blob, len, NULL) == LAUNCHCORE_PROVISION_ERR_FORMAT);
    const entry_t twice[] = {{1, "a", 1}, {1, "b", 1}};
    len = build(buf, 1, twice, 2, NULL, 0);
    assert(launchcore_provision_check_blob(blob, len, NULL) == LAUNCHCORE_PROVISION_ERR_FORMAT);
    const entry_t zero_tag[] = {{0, "a", 1}};
    len = build(buf, 1, zero_tag, 1, NULL, 0);
    assert(launchcore_provision_check_blob(blob, len, NULL) == LAUNCHCORE_PROVISION_ERR_FORMAT);
    len = build(buf, 0, entries, 3, NULL, 0); /* sequence 0 */
    assert(launchcore_provision_check_blob(blob, len, NULL) == LAUNCHCORE_PROVISION_ERR_FORMAT);
    len = build(buf, 1, entries, 3, NULL, 0);
    blob[40] = 1u; /* reserved */
    assert(launchcore_provision_check_blob(blob, len, NULL) == LAUNCHCORE_PROVISION_ERR_FORMAT);
}

static void test_store_and_read(void)
{
    assert(launchcore_provision_info(NULL) == LAUNCHCORE_PROVISION_ERR_NONE);
    uint8_t out[64];
    size_t out_len = 0;
    assert(launchcore_provision_get(LAUNCHCORE_PROVISION_TAG_E2E_KEY, out, sizeof(out), &out_len) ==
        LAUNCHCORE_PROVISION_ERR_NONE);

    assert(install(5, NULL, GOOD_SIGNER) == LAUNCHCORE_PROVISION_OK);
    launchcore_provision_info_t info;
    assert(launchcore_provision_info(&info) == LAUNCHCORE_PROVISION_OK);
    assert(info.sequence == 5u && info.entry_count == 3u);
    size_t len = build(buf, 5, entries, 3, NULL, GOOD_SIGNER);
    uint8_t digest[32];
    assert(launchcore_sha256(&buf[LAUNCHCORE_PROVISION_PREFIX], len, digest));
    assert(memcmp(digest, info.sha256, 32) == 0 && info.blob_size == len);

    assert(launchcore_provision_get(LAUNCHCORE_PROVISION_TAG_E2E_KEY, out, sizeof(out), &out_len) ==
        LAUNCHCORE_PROVISION_OK);
    assert(out_len == 32u && memcmp(out, e2e_key, 32) == 0);
    assert(launchcore_provision_get(LAUNCHCORE_PROVISION_TAG_DEVICE_NAME, out, sizeof(out), &out_len) ==
        LAUNCHCORE_PROVISION_OK);
    assert(out_len == 6u && memcmp(out, "h7-001", 6) == 0);
    assert(launchcore_provision_get(0x8001u, out, sizeof(out), &out_len) == LAUNCHCORE_PROVISION_OK && out_len == 1u);
    assert(launchcore_provision_get(LAUNCHCORE_PROVISION_TAG_BOARD_CONFIG, out, sizeof(out), &out_len) ==
        LAUNCHCORE_PROVISION_ERR_NOT_FOUND);
    assert(launchcore_provision_get(LAUNCHCORE_PROVISION_TAG_E2E_KEY, out, 8, &out_len) ==
        LAUNCHCORE_PROVISION_ERR_TOO_SMALL && out_len == 32u);

    /* The same blob again: accepted, nothing written. Older or equal-but-
     * different: refused (no replay of a retired key). Newer: replaces. */
    assert(install(5, NULL, GOOD_SIGNER) == LAUNCHCORE_PROVISION_OK);
    assert(install(4, NULL, GOOD_SIGNER) == LAUNCHCORE_PROVISION_ERR_ROLLBACK);
    const entry_t changed[] = {{LAUNCHCORE_PROVISION_TAG_DEVICE_NAME, "h7-002", 6}};
    len = build(buf, 5, changed, 1, NULL, GOOD_SIGNER);
    assert(launchcore_provision_install(buf, len) == LAUNCHCORE_PROVISION_ERR_ROLLBACK);
    len = build(buf, 6, changed, 1, NULL, GOOD_SIGNER);
    assert(launchcore_provision_install(buf, len) == LAUNCHCORE_PROVISION_OK);
    assert(launchcore_provision_get(LAUNCHCORE_PROVISION_TAG_E2E_KEY, out, sizeof(out), &out_len) ==
        LAUNCHCORE_PROVISION_ERR_NOT_FOUND);
    assert(launchcore_provision_info(&info) == LAUNCHCORE_PROVISION_OK && info.sequence == 6u);
}

static void test_device_binding(void)
{
    uint8_t uid[16] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xA0, 0xB0, 0xC0};
    have_uid = false;
    assert(install(10, uid, GOOD_SIGNER) == LAUNCHCORE_PROVISION_ERR_DEVICE);
    have_uid = true;
    memcpy(device_uid, uid, 16);
    device_uid[0] ^= 1u;
    assert(install(10, uid, GOOD_SIGNER) == LAUNCHCORE_PROVISION_ERR_DEVICE);
    device_uid[0] ^= 1u;
    assert(install(10, uid, GOOD_SIGNER) == LAUNCHCORE_PROVISION_OK);
    have_uid = false;
}

static void test_signature_policy(void)
{
#if LAUNCHCORE_SIGNING
    assert(install(20, NULL, 0) == LAUNCHCORE_PROVISION_ERR_SIGNATURE);   /* unsigned */
    assert(install(20, NULL, 2) == LAUNCHCORE_PROVISION_ERR_SIGNATURE);   /* untrusted key */
    size_t len = build(buf, 20, entries, 3, NULL, 1);
    buf[LAUNCHCORE_PROVISION_PREFIX + 64 + 12 + 4] ^= 1u;                /* tampered E2E key */
    assert(launchcore_provision_install(buf, len) == LAUNCHCORE_PROVISION_ERR_SIGNATURE);
    len = build(buf, 20, entries, 3, NULL, 1);
    buf[LAUNCHCORE_PROVISION_PREFIX + 12] = 21u;                          /* sequence bumped */
    assert(launchcore_provision_install(buf, len) == LAUNCHCORE_PROVISION_ERR_SIGNATURE);
#else
    size_t len = build(buf, 20, entries, 3, NULL, 0);
    buf[LAUNCHCORE_PROVISION_PREFIX + len - 1u] = 1u;                    /* "unsigned" with a signature */
    assert(launchcore_provision_install(buf, len) == LAUNCHCORE_PROVISION_ERR_SIGNATURE);
    launchcore_provision_info_t before;
    assert(launchcore_provision_info(&before) == LAUNCHCORE_PROVISION_OK && before.sequence == 10u);
    assert(install(20, NULL, 1) == LAUNCHCORE_PROVISION_OK);              /* signed: accepted, unchecked */
#endif
    launchcore_provision_info_t info;
    assert(launchcore_provision_info(&info) == LAUNCHCORE_PROVISION_OK &&
        info.sequence == (LAUNCHCORE_SIGNING ? 10u : 20u));
}

static void test_corruption(void)
{
    const launchcore_storage_layout_t *layout = launchcore_storage_driver()->layout();
    uint8_t byte;
    uint32_t addr = layout->provision_base + 16u + 70u;
    assert(launchcore_storage_driver()->read(addr, &byte, 1) == LAUNCHCORE_STORAGE_OK);
    byte ^= 0x01u;
    assert(launchcore_storage_driver()->write(addr, &byte, 1) == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_provision_info(NULL) == LAUNCHCORE_PROVISION_ERR_CORRUPT);
    uint8_t out[64];
    size_t out_len;
    assert(launchcore_provision_get(LAUNCHCORE_PROVISION_TAG_E2E_KEY, out, sizeof(out), &out_len) ==
        LAUNCHCORE_PROVISION_ERR_CORRUPT);
    /* A corrupt record does not block re-provisioning, at any sequence. */
    assert(install(1, NULL, GOOD_SIGNER) == LAUNCHCORE_PROVISION_OK);
    /* Erased region (e.g. after an RDP regression): not provisioned. */
    assert(launchcore_storage_driver()->erase(layout->provision_base, layout->provision_size) == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_provision_info(NULL) == LAUNCHCORE_PROVISION_ERR_NONE);
}

int main(void)
{
#if LAUNCHCORE_SIGNING
    uint8_t seed[32];
    memset(seed, 0x41, sizeof(seed)); /* TEST ONLY */
    crypto_ed25519_key_pair(sk_trusted, pk_trusted, seed);
    memset(seed, 0x42, sizeof(seed));
    crypto_ed25519_key_pair(sk_rogue, pk_rogue, seed);
    memcpy(table[0].key, pk_trusted, 32);
#endif
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
    test_structure();
    test_store_and_read();
    test_device_binding();
    test_signature_policy();
    test_corruption();
    printf("provision (%s): ok\n", LAUNCHCORE_SIGNING ? "signing" : "no-sign");
    return 0;
}
