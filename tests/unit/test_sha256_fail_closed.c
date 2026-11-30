/*
 * SHA-256 failures fail closed on every validation path.
 *
 * This program supplies its own launchcore_sha256_* backend: the software
 * implementation, plus a switch that makes final report failure while still
 * writing the correct digest. A caller that looked at the digest bytes
 * instead of the return code would accept the data; every path must refuse
 * it. Separately, any artifact declaring an all-zero digest (the failure
 * marker of the shipped backends) is refused even when hashing works.
 */
#include "launchcore/boot.h"
#include "launchcore/bootloader_update.h"
#include "launchcore/bundle.h"
#include "launchcore/delta.h"
#include "launchcore/hmac_sha256.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/platform.h"
#include "launchcore/recovery.h"
#include "launchcore/storage.h"
#include "launchcore/update.h"
#include <assert.h>
#include <string.h>

/* ---- SHA-256 backend under test control ---------------------------------- */
#define launchcore_sha256_init sw_sha256_init
#define launchcore_sha256_update sw_sha256_update
#define launchcore_sha256_final sw_sha256_final
#define launchcore_sha256 sw_sha256
#include "../../bootloader/src/sha256.c"
#undef launchcore_sha256_init
#undef launchcore_sha256_update
#undef launchcore_sha256_final
#undef launchcore_sha256

static bool sha_fail;      /* final reports failure ... */
static unsigned sha_finals; /* ... but still writes the right digest */

void launchcore_sha256_init(launchcore_sha256_ctx_t *ctx) { sw_sha256_init(ctx); }
void launchcore_sha256_update(launchcore_sha256_ctx_t *ctx, const void *data, size_t len)
{
    sw_sha256_update(ctx, data, len);
}
bool launchcore_sha256_final(launchcore_sha256_ctx_t *ctx, uint8_t out[32])
{
    ++sha_finals;
    bool ok = sw_sha256_final(ctx, out);
    return ok && !sha_fail;
}
bool launchcore_sha256(const void *data, size_t len, uint8_t out[32])
{
    launchcore_sha256_ctx_t ctx;
    launchcore_sha256_init(&ctx);
    launchcore_sha256_update(&ctx, data, len);
    return launchcore_sha256_final(&ctx, out);
}

/* ---- platform hooks referenced by the core -------------------------------- */
bool platform_verify_bootloader_signature(const uint8_t hash[32], const uint8_t *signature, uint32_t signature_len)
{
    (void)hash;
    (void)signature;
    return signature_len == 1u;
}
bool platform_flash_bootloader_image(uint32_t source_addr, uint32_t image_size)
{
    (void)source_addr;
    (void)image_size;
    return false;
}
void platform_system_reset(void) {}

/* ---- helpers ------------------------------------------------------------- */
#define PAYLOAD_SIZE (LAUNCHCORE_VALIDATE_CHUNK_SIZE + 37u)
static uint8_t payload[PAYLOAD_SIZE];

static void make_image(launchcore_image_header_t *h, uint32_t base, bool blank_hash)
{
    for (size_t i = 0; i < PAYLOAD_SIZE; ++i) payload[i] = (uint8_t)(i * 7u + 3u);
    memset(h, 0, sizeof(*h));
    h->magic = LAUNCHCORE_IMAGE_MAGIC;
    h->header_version = LAUNCHCORE_IMAGE_HEADER_VERSION;
    h->header_size = sizeof(*h);
    h->image_size = PAYLOAD_SIZE;
    h->image_crc32 = launchcore_crc32(payload, PAYLOAD_SIZE);
    if (!blank_hash) assert(sw_sha256(payload, PAYLOAD_SIZE, h->image_sha256));
    h->image_flags = LAUNCHCORE_IMAGE_FLAG_APPLICATION;
    h->slot_base_addr = base;
    h->vector_table_addr = base + sizeof(*h);
    h->entry_addr = base + sizeof(*h) + 1u;
    h->header_crc32 = launchcore_image_header_crc(h);
}

static void store(uint32_t addr, const void *data, uint32_t len)
{
    assert(launchcore_storage_driver()->write(addr, data, len) == LAUNCHCORE_STORAGE_OK);
}

static void reset_flash(void)
{
    const launchcore_storage_layout_t *l = launchcore_storage_driver()->layout();
    assert(launchcore_storage_driver()->erase(0u, l->metadata1_base + l->metadata_size) == LAUNCHCORE_STORAGE_OK);
}

typedef enum { MODE_OK, MODE_SHA_ERROR, MODE_BLANK_HASH, MODE_BLANK_HASH_AND_ERROR } mode_t_;

static void set_mode(mode_t_ m, bool *blank)
{
    sha_fail = m == MODE_SHA_ERROR || m == MODE_BLANK_HASH_AND_ERROR;
    *blank = m == MODE_BLANK_HASH || m == MODE_BLANK_HASH_AND_ERROR;
}

/* ---- paths --------------------------------------------------------------- */
static bool boot_path(mode_t_ m)
{
    bool blank;
    launchcore_image_header_t h;
    reset_flash();
    make_image(&h, launchcore_slot_base(LAUNCHCORE_SLOT_B), m == MODE_BLANK_HASH || m == MODE_BLANK_HASH_AND_ERROR);
    store(launchcore_slot_base(LAUNCHCORE_SLOT_B), &h, sizeof(h));
    store(launchcore_slot_base(LAUNCHCORE_SLOT_B) + sizeof(h), payload, PAYLOAD_SIZE);
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    md.pending_slot = LAUNCHCORE_SLOT_B;
    md.slot_b_state = LAUNCHCORE_SLOT_PENDING;
    memcpy(md.slot_b_hash, h.image_sha256, sizeof(md.slot_b_hash));
    set_mode(m, &blank);
    launchcore_image_header_t out;
    bool ok = launchcore_boot_check_slot(&md, LAUNCHCORE_SLOT_B, true, &out) == LAUNCHCORE_UPDATE_REASON_NONE;
    /* The plain image validators agree. */
    bool direct = launchcore_image_validate(&h, payload) == LAUNCHCORE_IMAGE_OK;
    assert(ok == direct);
    sha_fail = false;
    return ok;
}

static bool update_finish_path(mode_t_ m)
{
    bool blank;
    reset_flash();
    launchcore_image_header_t h;
    make_image(&h, launchcore_slot_base(LAUNCHCORE_SLOT_A), m == MODE_BLANK_HASH || m == MODE_BLANK_HASH_AND_ERROR);
    launchcore_update_info_t info;
    memset(&info, 0, sizeof(info));
    info.image_size = sizeof(h) + PAYLOAD_SIZE;
    assert(launchcore_update_begin(&info) == LAUNCHCORE_OK);
    assert(launchcore_update_write(&h, sizeof(h)) == LAUNCHCORE_OK);
    assert(launchcore_update_write(payload, PAYLOAD_SIZE) == LAUNCHCORE_OK);
    set_mode(m, &blank);
    launchcore_status_t st = launchcore_update_finish();
    sha_fail = false;
    if (st != LAUNCHCORE_OK) {
        assert(st == LAUNCHCORE_ERR_BAD_IMAGE);
        assert(launchcore_update_abort() == LAUNCHCORE_OK);
        launchcore_metadata_t md;
        (void)launchcore_metadata_read_latest(&md);
        assert(md.pending_slot == LAUNCHCORE_SLOT_NONE);
    }
    return st == LAUNCHCORE_OK;
}

static bool recovery_path(mode_t_ m)
{
    bool blank;
    reset_flash();
    launchcore_image_header_t h;
    make_image(&h, launchcore_slot_base(LAUNCHCORE_SLOT_A), m == MODE_BLANK_HASH || m == MODE_BLANK_HASH_AND_ERROR);
    assert(launchcore_recovery_install_begin(sizeof(h) + PAYLOAD_SIZE) == LAUNCHCORE_RECOVERY_OK);
    assert(launchcore_recovery_install_write(&h, sizeof(h)) == LAUNCHCORE_RECOVERY_OK);
    assert(launchcore_recovery_install_write(payload, PAYLOAD_SIZE) == LAUNCHCORE_RECOVERY_OK);
    set_mode(m, &blank);
    launchcore_recovery_status_t st = launchcore_recovery_install_finish();
    sha_fail = false;
    launchcore_metadata_t md;
    (void)launchcore_metadata_read_latest(&md);
    if (st != LAUNCHCORE_RECOVERY_OK) assert(md.pending_slot == LAUNCHCORE_SLOT_NONE);
    return st == LAUNCHCORE_RECOVERY_OK;
}

static uint8_t bootloader_blob[300];

/* App-only bundle (app header validation) and bootloader-only bundle
 * (artifact CRC32/SHA-256 in bundle_update.c). */
static bool bundle_path(mode_t_ m, bool with_bootloader)
{
    bool blank_decl = m == MODE_BLANK_HASH || m == MODE_BLANK_HASH_AND_ERROR;
    bool blank;
    reset_flash();
    launchcore_image_header_t h;
    make_image(&h, launchcore_slot_base(LAUNCHCORE_SLOT_A), with_bootloader ? false : blank_decl);
    launchcore_bundle_header_t b;
    memset(&b, 0, sizeof(b));
    b.magic = LAUNCHCORE_BUNDLE_MAGIC;
    b.version = LAUNCHCORE_BUNDLE_VERSION;
    b.header_size = sizeof(b);
    if (with_bootloader) {
        for (size_t i = 0; i < sizeof(bootloader_blob); ++i) bootloader_blob[i] = (uint8_t)(i ^ 0x5Au);
        b.bootloader_offset = sizeof(b);
        b.bootloader_size = sizeof(bootloader_blob);
        b.bootloader_version = 1u; /* not newer: validated, then reported */
        b.bootloader_crc32 = launchcore_crc32(bootloader_blob, sizeof(bootloader_blob));
        if (!blank_decl) assert(sw_sha256(bootloader_blob, sizeof(bootloader_blob), b.bootloader_sha256));
        b.bootloader_signature_size = 1u;
        b.total_size = sizeof(b) + sizeof(bootloader_blob);
    } else {
        b.app_offset = sizeof(b);
        b.app_size = sizeof(h) + PAYLOAD_SIZE;
        memcpy(b.app_sha256, h.image_sha256, sizeof(b.app_sha256));
        b.total_size = sizeof(b) + b.app_size;
    }
    b.header_crc32 = launchcore_bundle_header_crc(&b);
    assert(launchcore_bundle_update_begin(b.total_size) == LAUNCHCORE_OK);
    assert(launchcore_bundle_update_write(&b, sizeof(b)) == LAUNCHCORE_OK);
    if (with_bootloader) {
        assert(launchcore_bundle_update_write(bootloader_blob, sizeof(bootloader_blob)) == LAUNCHCORE_OK);
    } else {
        assert(launchcore_bundle_update_write(&h, sizeof(h)) == LAUNCHCORE_OK);
        assert(launchcore_bundle_update_write(payload, PAYLOAD_SIZE) == LAUNCHCORE_OK);
    }
    set_mode(m, &blank);
    launchcore_status_t st = launchcore_bundle_update_finish();
    sha_fail = false;
    if (st != LAUNCHCORE_OK) {
        assert(st == LAUNCHCORE_ERR_BAD_IMAGE);
        assert(launchcore_bundle_update_abort() == LAUNCHCORE_OK);
    }
    return st == LAUNCHCORE_OK;
}

static bool staged_bootloader_path(mode_t_ m)
{
    bool blank;
    reset_flash();
    const launchcore_storage_layout_t *l = launchcore_storage_driver()->layout();
    for (size_t i = 0; i < sizeof(bootloader_blob); ++i) bootloader_blob[i] = (uint8_t)(i * 3u);
    store(l->bootloader_staging_base, bootloader_blob, sizeof(bootloader_blob));
    launchcore_bootloader_update_manifest_t mf;
    memset(&mf, 0, sizeof(mf));
    mf.magic = LAUNCHCORE_BOOTLOADER_UPDATE_MAGIC;
    mf.version = LAUNCHCORE_BOOTLOADER_UPDATE_VERSION;
    mf.size = sizeof(mf);
    mf.bootloader_image_addr = l->bootloader_staging_base;
    mf.bootloader_image_size = sizeof(bootloader_blob);
    mf.bootloader_crc32 = launchcore_crc32(bootloader_blob, sizeof(bootloader_blob));
    if (!(m == MODE_BLANK_HASH || m == MODE_BLANK_HASH_AND_ERROR)) {
        assert(sw_sha256(bootloader_blob, sizeof(bootloader_blob), mf.bootloader_sha256));
    }
    mf.bootloader_signature_size = 1u;
    mf.manifest_crc32 = launchcore_bootloader_update_manifest_crc(&mf);
    set_mode(m, &blank);
    launchcore_bootloader_update_status_t st = launchcore_bootloader_update_verify_staged(&mf);
    sha_fail = false;
    return st == LAUNCHCORE_BOOTLOADER_UPDATE_OK;
}

static void test_delta_header_blank_hashes(void)
{
    launchcore_delta_header_t d;
    memset(&d, 0, sizeof(d));
    d.magic = LAUNCHCORE_DELTA_MAGIC;
    d.version = LAUNCHCORE_DELTA_VERSION;
    d.header_size = sizeof(d);
    d.total_size = sizeof(d) + 16u;
    d.erase_size = 0x1000u;
    d.base_image_size = 100u;
    d.target_image_size = 100u;
    d.record_count = 1u;
    d.records_offset = sizeof(d);
    memset(d.base_sha256, 0x11, sizeof(d.base_sha256));
    memset(d.target_sha256, 0x22, sizeof(d.target_sha256));
    d.header_crc32 = launchcore_delta_header_crc(&d);
    assert(launchcore_delta_header_is_valid(&d, 0x10000u));
    memset(d.base_sha256, 0, sizeof(d.base_sha256));
    d.header_crc32 = launchcore_delta_header_crc(&d);
    assert(!launchcore_delta_header_is_valid(&d, 0x10000u));
    memset(d.base_sha256, 0x11, sizeof(d.base_sha256));
    memset(d.target_sha256, 0, sizeof(d.target_sha256));
    d.header_crc32 = launchcore_delta_header_crc(&d);
    assert(!launchcore_delta_header_is_valid(&d, 0x10000u));
}

static void test_hmac_fails_closed(void)
{
    static const uint8_t key[32] = {
        /* TEST ONLY */ 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
        17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32};
    uint8_t hash[32];
    uint8_t sig[32];
    assert(launchcore_sha256("image", 5u, hash));
    assert(launchcore_hmac_sha256(key, sizeof(key), hash, sizeof(hash), sig));
    assert(launchcore_verify_bootloader_signature_hmac(hash, sig, sizeof(sig), key, sizeof(key)));
    sha_fail = true;
    uint8_t failed[32];
    assert(!launchcore_hmac_sha256(key, sizeof(key), hash, sizeof(hash), failed));
    assert(launchcore_sha256_digest_is_blank(failed));
    assert(!launchcore_verify_bootloader_signature_hmac(hash, sig, sizeof(sig), key, sizeof(key)));
    sha_fail = false;
    uint8_t blank[32] = {0};
    assert(launchcore_hmac_sha256(key, sizeof(key), blank, sizeof(blank), sig));
    assert(!launchcore_verify_bootloader_signature_hmac(blank, sig, sizeof(sig), key, sizeof(key)));
}

int main(void)
{
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);

    /* Software backend error paths report failure. */
    uint8_t out[32];
    assert(!sw_sha256_final(NULL, out));
    assert(launchcore_sha256_digest_is_blank(out));

    static const mode_t_ bad[] = {MODE_SHA_ERROR, MODE_BLANK_HASH, MODE_BLANK_HASH_AND_ERROR};
    assert(boot_path(MODE_OK));
    assert(update_finish_path(MODE_OK));
    assert(recovery_path(MODE_OK));
    assert(bundle_path(MODE_OK, false));
    assert(bundle_path(MODE_OK, true));
    assert(staged_bootloader_path(MODE_OK));
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        unsigned before = sha_finals;
        assert(!boot_path(bad[i]));
        assert(!update_finish_path(bad[i]));
        assert(!recovery_path(bad[i]));
        assert(!bundle_path(bad[i], false));
        assert(!bundle_path(bad[i], true));
        assert(!staged_bootloader_path(bad[i]));
        (void)before;
    }

    /* A blank declared hash is refused before any hashing. */
    launchcore_image_header_t h;
    make_image(&h, 0u, true);
    unsigned before = sha_finals;
    assert(launchcore_image_validate_header(&h) == LAUNCHCORE_IMAGE_ERR_IMAGE_HASH);
    assert(sha_finals == before);

    test_delta_header_blank_hashes();
    test_hmac_fails_closed();
    return 0;
}
