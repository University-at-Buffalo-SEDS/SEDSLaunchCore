/*
 * Bootloader flashing of a board whose slots live in external flash: the LCRP
 * core (revision 2) over the H7 Prototype route table (internal flash with
 * 32-byte words for metadata and the provisioning record; HyperFlash at
 * 0x90000000 with 256 KiB sectors, 16-byte ECC units, lazy erase, XIP), on a
 * signing build. Covers what launchcore_flash.py does: CAPS, install with
 * FINISH_STAY, Ed25519 checks over the external slot, provisioning into
 * internal flash, then RESET; and the refusals.
 */
#include "launchcore/boot.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/provision.h"
#include "launchcore/recovery_lcrp.h"
#include "launchcore/signing.h"
#include "launchcore/storage_route.h"
#include "monocypher-ed25519.h"
#include "route_mock_backend.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define INTERNAL_BASE 0x08000000u
#define INTERNAL_SIZE 0x00100000u
#define INTERNAL_SECTOR 0x00020000u
#define INTERNAL_WORD 32u
#define METADATA0_BASE 0x08020000u
#define METADATA1_BASE 0x08040000u
#define METADATA_BYTES 0x00020000u
#define PERSIST_BASE 0x08060000u
#define PERSIST_SIZE 0x00040000u
#define BL_STAGING_BASE 0x080A0000u
#define BL_STAGING_SIZE 0x00020000u
#define PROVISION_BASE 0x080C0000u
#define PROVISION_SIZE 0x00020000u
#define HF_BASE 0x90000000u
#define HF_SIZE 0x04000000u
#define HF_SECTOR 0x00040000u
#define HF_ECC_UNIT 16u
#define SLOT_A_BASE 0x90040000u
#define SLOT_B_BASE 0x91040000u
#define SLOT_SIZE 0x01000000u
#define HEADER 0x400u

MOCK_BACKEND(internal, INTERNAL_BASE, INTERNAL_SIZE, INTERNAL_SECTOR, INTERNAL_WORD)
MOCK_BACKEND(hf, HF_BASE, HF_SIZE, HF_SECTOR, HF_ECC_UNIT)

static const launchcore_storage_layout_t layout = {
    .slot_a_base = SLOT_A_BASE, .slot_a_size = SLOT_SIZE,
    .slot_b_base = SLOT_B_BASE, .slot_b_size = SLOT_SIZE,
    .metadata0_base = METADATA0_BASE, .metadata1_base = METADATA1_BASE, .metadata_size = METADATA_BYTES,
    .bootloader_base = INTERNAL_BASE, .bootloader_size = 0x00020000u,
    .bootloader_staging_base = BL_STAGING_BASE, .bootloader_staging_size = BL_STAGING_SIZE,
    .persistent_data_base = PERSIST_BASE, .persistent_data_size = PERSIST_SIZE,
    .persistent_data_erase_size = INTERNAL_SECTOR, .persistent_data_write_size = INTERNAL_WORD,
    .slot_erase_size = HF_SECTOR, .supports_xip = true,
    .provision_base = PROVISION_BASE, .provision_size = PROVISION_SIZE,
};
static const launchcore_storage_window_t internal_writable[] = {
    {METADATA0_BASE, METADATA_BYTES}, {METADATA1_BASE, METADATA_BYTES}, {PERSIST_BASE, PERSIST_SIZE},
    {BL_STAGING_BASE, BL_STAGING_SIZE}, {PROVISION_BASE, PROVISION_SIZE},
};
static const launchcore_storage_window_t hf_writable[] = {{SLOT_A_BASE, SLOT_SIZE}, {SLOT_B_BASE, SLOT_SIZE}};
static uint32_t internal_words[LAUNCHCORE_STORAGE_ROUTE_UNIT_MAP_WORDS(INTERNAL_SIZE, INTERNAL_WORD)];
static const launchcore_storage_route_t routes[] = {
    {INTERNAL_BASE, INTERNAL_SIZE, &internal_backend, {INTERNAL_SECTOR, INTERNAL_WORD},
     LAUNCHCORE_STORAGE_ROUTE_NO_REPROGRAM | LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT, internal_writable, 5u,
     internal_words},
    {HF_BASE, HF_SIZE, &hf_backend, {HF_SECTOR, HF_ECC_UNIT},
     LAUNCHCORE_STORAGE_ROUTE_LAZY_ERASE | LAUNCHCORE_STORAGE_ROUTE_NO_REPROGRAM |
         LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT | LAUNCHCORE_STORAGE_ROUTE_MEMORY_MAPPED,
     hf_writable, 2u, NULL},
};
static const launchcore_storage_route_table_t table = {&layout, routes, 2u};

/* ---- keys (throwaway test seeds) ----------------------------------------- */
static uint8_t sk[64], pk[32], rogue_sk[64], rogue_pk[32];
static launchcore_public_key_t keys[1];
const launchcore_public_key_t *launchcore_signing_public_keys(size_t *count)
{
    *count = 1u;
    return keys;
}
static const uint8_t uid[16] = {0x31, 0x00, 0x2A, 0x00, 0x05, 0x51, 0x33, 0x30, 0x32, 0x39, 0x35, 0x37};
bool launchcore_platform_device_uid(uint8_t out[16])
{
    memcpy(out, uid, 16);
    return true;
}
void platform_system_reset(void) {}

/* ---- in-memory byte link ------------------------------------------------- */
static uint8_t rx[4096];
static size_t rx_len, rx_pos;
static uint8_t tx[512];
static size_t tx_len;
static uint32_t clock_ms;
static bool resets;
static bool link_read(uint8_t *byte, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (rx_pos == rx_len) return false;
    *byte = rx[rx_pos++];
    return true;
}
static void link_write(const uint8_t *data, size_t len)
{
    assert(tx_len + len <= sizeof(tx));
    memcpy(&tx[tx_len], data, len);
    tx_len += len;
}
static uint32_t link_now(void) { return clock_ms++; }
static void link_reset(void) { resets = true; }
static const launchcore_lcrp_port_t port = {link_read, link_write, link_now, NULL, NULL, link_reset};
static launchcore_lcrp_t lcrp;

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Sends one request, runs the core once; returns the status, copies the
 * response payload beyond the standard 8 bytes to extra. */
static uint32_t request(uint8_t op, uint32_t offset, const uint8_t *payload, uint16_t len, uint8_t *extra,
    size_t *extra_len, launchcore_lcrp_result_t *result)
{
    uint8_t frame[16];
    put32(frame, LAUNCHCORE_LCRP_MAGIC);
    frame[4] = LAUNCHCORE_LCRP_VERSION;
    frame[5] = op;
    frame[6] = (uint8_t)len;
    frame[7] = (uint8_t)(len >> 8);
    put32(&frame[8], offset);
    uint32_t crc = launchcore_crc32_update(launchcore_crc32(frame, 12), payload, len);
    put32(&frame[12], crc);
    rx_len = rx_pos = 0;
    memcpy(rx, frame, 16);
    if (len) memcpy(&rx[16], payload, len);
    rx_len = 16u + len;
    tx_len = 0;
    launchcore_lcrp_result_t r = launchcore_lcrp_poll(&lcrp, 1000u);
    if (result != NULL) *result = r;
    assert(r != LAUNCHCORE_LCRP_IDLE && tx_len >= 24u && tx[5] == (op | 0x80u));
    size_t payload_len = (size_t)tx[6] | ((size_t)tx[7] << 8);
    assert(tx_len == 16u + payload_len);
    if (extra != NULL) memcpy(extra, &tx[24], payload_len - 8u);
    if (extra_len != NULL) *extra_len = payload_len - 8u;
    return get32(&tx[8]);
}

static uint8_t image[HEADER + 300u * 1024u + 5u];

static size_t make_image(uint32_t slot_base, const uint8_t *signing_key, const uint8_t *public_key)
{
    size_t payload_size = sizeof(image) - HEADER;
    uint8_t *payload = &image[HEADER];
    for (size_t i = 0; i < payload_size; ++i) payload[i] = (uint8_t)(i * 29u + 3u);
    launchcore_image_header_t h;
    memset(image, 0, HEADER);
    memset(&h, 0, sizeof(h));
    h.magic = LAUNCHCORE_IMAGE_MAGIC;
    h.header_version = LAUNCHCORE_IMAGE_HEADER_VERSION;
    h.header_size = HEADER;
    h.image_size = (uint32_t)payload_size;
    h.image_crc32 = launchcore_crc32(payload, payload_size);
    assert(launchcore_sha256(payload, payload_size, h.image_sha256));
    h.version_major = 2u;
    h.image_flags = LAUNCHCORE_IMAGE_FLAG_APPLICATION | LAUNCHCORE_IMAGE_FLAG_XIP;
    h.slot_base_addr = slot_base;
    h.vector_table_addr = slot_base + HEADER;
    h.entry_addr = slot_base + HEADER + 0x101u;
    h.min_bootloader_version = 1u;
    if (signing_key != NULL) {
        h.image_flags |= LAUNCHCORE_IMAGE_FLAG_SIGNED;
        h.signature_key_id = launchcore_public_key_id(public_key);
        uint8_t message[LAUNCHCORE_SIGNING_IMAGE_MESSAGE_SIZE];
        launchcore_signing_image_message(&h, message);
        crypto_ed25519_sign(h.signature, signing_key, message, sizeof(message));
    }
    h.header_crc32 = launchcore_image_header_crc(&h);
    memcpy(image, &h, sizeof(h));
    return sizeof(image);
}

/* BEGIN, DATA in 256-byte chunks; returns the FINISH status. */
static uint32_t install(size_t size, uint32_t finish_offset, launchcore_lcrp_result_t *result)
{
    assert(request(LAUNCHCORE_LCRP_OP_BEGIN, (uint32_t)size, NULL, 0, NULL, NULL, NULL) == 0u);
    for (size_t off = 0; off < size; off += 256u) {
        uint16_t n = (uint16_t)(size - off < 256u ? size - off : 256u);
        uint32_t status = request(LAUNCHCORE_LCRP_OP_DATA, (uint32_t)off, &image[off], n, NULL, NULL, NULL);
        if (status != 0u) return status;
    }
    return request(LAUNCHCORE_LCRP_OP_FINISH, finish_offset, NULL, 0, NULL, NULL, result);
}

static size_t provision_blob(uint8_t *blob, uint32_t sequence)
{
    static const uint8_t e2e[32] = {9, 8, 7, 6, 5, 4, 3, 2, 1}; /* TEST ONLY */
    memset(blob, 0, 64);
    size_t off = 64;
    blob[off++] = 0x02; blob[off++] = 0; blob[off++] = 32; blob[off++] = 0;
    memcpy(&blob[off], e2e, 32);
    off += 32;
    size_t total = off + 64;
    put32(&blob[0], LAUNCHCORE_PROVISION_MAGIC);
    blob[4] = 1; blob[6] = 64;
    put32(&blob[8], (uint32_t)total);
    put32(&blob[12], sequence);
    put32(&blob[16], launchcore_public_key_id(pk));
    blob[20] = 1;               /* one entry */
    blob[22] = LAUNCHCORE_PROVISION_FLAG_SIGNED;
    memcpy(&blob[24], uid, 16); /* bound to this device */
    uint8_t message[16 + 256];
    launchcore_signing_domain(message, LAUNCHCORE_SIGNING_DOMAIN_PROVISION);
    memcpy(&message[16], blob, off);
    crypto_ed25519_sign(&blob[off], sk, message, 16 + off);
    return total;
}

int main(void)
{
    uint8_t seed[32];
    memset(seed, 0x61, 32); /* TEST ONLY */
    crypto_ed25519_key_pair(sk, pk, seed);
    memset(seed, 0x62, 32);
    crypto_ed25519_key_pair(rogue_sk, rogue_pk, seed);
    memcpy(keys[0].key, pk, 32);

    assert(launchcore_storage_route_configure(&table) == LAUNCHCORE_STORAGE_OK);
    launchcore_storage_set_driver(&launchcore_storage_route_driver);
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
    launchcore_lcrp_init(&lcrp, &port);
    assert(LAUNCHCORE_LCRP_WRITE_ALIGN == HF_ECC_UNIT);

    /* CAPS: what the flash tool checks before sending anything. */
    uint8_t extra[64];
    size_t extra_len;
    assert(request(LAUNCHCORE_LCRP_OP_CAPS, 0, NULL, 0, extra, &extra_len, NULL) == 0u && extra_len == 52u);
    assert((get32(&extra[0]) & 0xFFFFu) == LAUNCHCORE_LCRP_REVISION);
    uint32_t features = get32(&extra[0]) >> 16;
    assert(features & LAUNCHCORE_LCRP_FEATURE_PROVISION && features & LAUNCHCORE_LCRP_FEATURE_FINISH_STAY);
    assert(features & LAUNCHCORE_LCRP_FEATURE_DEVICE_UID);
    assert(get32(&extra[8]) == SLOT_A_BASE && get32(&extra[12]) == HF_ECC_UNIT);
    assert((extra[16]) == LAUNCHCORE_SIGNING_MODE_ED25519 && extra[17] == 1u);
    assert(get32(&extra[20]) == launchcore_public_key_id(pk));
    assert(memcmp(&extra[36], uid, 16) == 0);

    /* A slot-B link is refused at the first DATA, before any external write. */
    hf_reset_counters();
    make_image(SLOT_B_BASE, sk, pk);
    assert(request(LAUNCHCORE_LCRP_OP_BEGIN, sizeof(image), NULL, 0, NULL, NULL, NULL) == 0u);
    assert(request(LAUNCHCORE_LCRP_OP_DATA, 0, image, 256, NULL, NULL, NULL) == LAUNCHCORE_RECOVERY_ERR_ARG);
    assert(hf_write_calls == 0u);
    (void)request(LAUNCHCORE_LCRP_OP_ABORT, 0, NULL, 0, NULL, NULL, NULL);

    /* Unsigned and untrusted images stream into the external slot but FINISH
     * refuses them; the slot is marked bad and never boots. */
    size_t size = make_image(SLOT_A_BASE, NULL, NULL);
    assert(install(size, LAUNCHCORE_LCRP_FINISH_STAY, NULL) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);
    launchcore_metadata_t md;
    (void)launchcore_metadata_read_latest(&md);
    assert(md.update_reason == LAUNCHCORE_UPDATE_REASON_UNSIGNED);
    size = make_image(SLOT_A_BASE, rogue_sk, rogue_pk);
    assert(install(size, LAUNCHCORE_LCRP_FINISH_STAY, NULL) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);

    /* Signed: verified over the external slot (Ed25519 + SHA-256 read back
     * through the route), only the sectors written are erased (lazy), and
     * FINISH_STAY keeps the bootloader in recovery. */
    hf_reset_counters();
    size = make_image(SLOT_A_BASE, sk, pk);
    launchcore_lcrp_result_t result;
    assert(install(size, LAUNCHCORE_LCRP_FINISH_STAY, &result) == 0u);
    assert(result == LAUNCHCORE_LCRP_HANDLED && !resets);
    assert(hf_dirty_writes == 0u);
    uint32_t first = (SLOT_A_BASE - HF_BASE) / HF_SECTOR;
    assert(hf_sector_erases[first] >= 1u && hf_sector_erases[first + 1u] >= 1u);
    assert(hf_sector_erases[first + 2u] == 0u && hf_sector_erases[first + 63u] == 0u);
    (void)launchcore_metadata_read_latest(&md);
    assert(md.pending_slot == LAUNCHCORE_SLOT_A);
    launchcore_image_header_t header;
    assert(launchcore_boot_check_slot(&md, LAUNCHCORE_SLOT_A, true, &header) == LAUNCHCORE_UPDATE_REASON_NONE);

    /* Provisioning into internal flash, bound to this MCU's UID. */
    uint8_t blob[256];
    size_t blob_len = provision_blob(blob, 1);
    assert(request(LAUNCHCORE_LCRP_OP_PROV_BEGIN, (uint32_t)blob_len, NULL, 0, NULL, NULL, NULL) == 0u);
    assert(request(LAUNCHCORE_LCRP_OP_PROV_DATA, 0, blob, 100, NULL, NULL, NULL) == 0u);
    assert(request(LAUNCHCORE_LCRP_OP_PROV_DATA, 100, &blob[100], (uint16_t)(blob_len - 100u), NULL, NULL, NULL) == 0u);
    assert(request(LAUNCHCORE_LCRP_OP_PROV_COMMIT, 0, NULL, 0, extra, &extra_len, NULL) == 0u);
    uint8_t digest[32];
    assert(launchcore_sha256(blob, blob_len, digest));
    assert(get32(&extra[0]) == 1u && get32(&extra[4]) == 1u && memcmp(&extra[16], digest, 32) == 0);
    assert(internal_dirty_writes == 0u && internal_sector_erases[(PROVISION_BASE - INTERNAL_BASE) / INTERNAL_SECTOR] == 1u);
    assert(hf_write_calls > 0u); /* the image went to HyperFlash ... */
    uint8_t key[32];
    size_t key_len;
    assert(launchcore_provision_get(LAUNCHCORE_PROVISION_TAG_E2E_KEY, key, sizeof(key), &key_len) ==
        LAUNCHCORE_PROVISION_OK && key_len == 32u && key[0] == 9u); /* ... the record to internal flash */

    /* A tampered blob is refused and the staging buffer wiped. */
    blob_len = provision_blob(blob, 2);
    blob[70] ^= 1u;
    assert(request(LAUNCHCORE_LCRP_OP_PROV_BEGIN, (uint32_t)blob_len, NULL, 0, NULL, NULL, NULL) == 0u);
    assert(request(LAUNCHCORE_LCRP_OP_PROV_DATA, 0, blob, (uint16_t)blob_len, NULL, NULL, NULL) == 0u);
    assert(request(LAUNCHCORE_LCRP_OP_PROV_COMMIT, 0, NULL, 0, NULL, NULL, NULL) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);
    for (size_t i = 0; i < sizeof(lcrp.provision); ++i) assert(lcrp.provision[i] == 0u); /* wiped */

    /* PROV_STATUS reports the stored record, then RESET. */
    assert(request(LAUNCHCORE_LCRP_OP_PROV_STATUS, 0, NULL, 0, extra, &extra_len, NULL) == 0u);
    assert(get32(&extra[0]) == 1u && get32(&extra[4]) == 1u);
    assert(request(LAUNCHCORE_LCRP_OP_RESET, 0, NULL, 0, NULL, NULL, &result) == 0u);
    assert(result == LAUNCHCORE_LCRP_RESET_PENDING);
    puts("lcrp_external_flash: ok");
    return 0;
}
