/*
 * Signing bootloader (LAUNCHCORE_SIGNING=1) accept/refuse cases on every path
 * that installs or boots an image or replaces the bootloader:
 *
 *   LCRP recovery install, staged (OTA/bundle) install, boot check,
 *   application-side pre-check, bootloader-update bundles, key rotation.
 *
 * Keys are throwaway test seeds; the "bootloader key table" is switched at
 * run time to model an old and a new bootloader.
 */
#include "launchcore/boot.h"
#include "launchcore/bootloader_update.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/recovery.h"
#include "launchcore/signing.h"
#include "launchcore/storage.h"
#include "launchcore/update_status.h"
#include "monocypher-ed25519.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#if LAUNCHCORE_TEST_HWCRC
#include "stm32_crc_mock.h" /* every CRC-32 on the modelled STM32 CRC unit */
#endif

#define HEADER_SIZE 0x200u
#define PAYLOAD_SIZE 700u
#define IMAGE_SIZE (HEADER_SIZE + PAYLOAD_SIZE)

typedef struct {
    uint8_t sk[64];
    uint8_t pk[32];
} test_key_t;

static test_key_t key_old, key_new, key_rogue;
static launchcore_public_key_t table[2];
static size_t table_count;

const launchcore_public_key_t *launchcore_signing_public_keys(size_t *count)
{
    *count = table_count;
    return table;
}

void platform_system_reset(void) {}

/* bootloader/src/main.c is compiled in as launchcore_test_bootloader_main(). */
int launchcore_test_bootloader_main(void);
void platform_early_init(void) {}
void platform_clock_init(void) {}
void platform_external_ram_init(void) {}
void platform_external_flash_init(void) {}
static uint32_t jumped_to;
void launchcore_jump_to_image(uint32_t vector_table_addr) { jumped_to = vector_table_addr; }

static void make_key(test_key_t *key, uint8_t fill)
{
    uint8_t seed[32]; /* TEST ONLY */
    memset(seed, fill, sizeof(seed));
    crypto_ed25519_key_pair(key->sk, key->pk, seed);
}

static void trust(const test_key_t *a, const test_key_t *b)
{
    table_count = 0;
    if (a != NULL) memcpy(table[table_count++].key, a->pk, 32);
    if (b != NULL) memcpy(table[table_count++].key, b->pk, 32);
}

static void sign_header(launchcore_image_header_t *h, const test_key_t *key)
{
    h->image_flags |= LAUNCHCORE_IMAGE_FLAG_SIGNED;
    h->signature_key_id = launchcore_public_key_id(key->pk);
    uint8_t message[LAUNCHCORE_SIGNING_IMAGE_MESSAGE_SIZE];
    launchcore_signing_image_message(h, message);
    crypto_ed25519_sign(h->signature, key->sk, message, sizeof(message));
    h->header_crc32 = launchcore_image_header_crc(h);
}

/* A packaged image for slot_base; key NULL leaves it unsigned. */
static void make_image(uint8_t image[IMAGE_SIZE], uint32_t slot_base, uint32_t minor, const test_key_t *key,
    uint32_t extra_flags)
{
    memset(image, 0, IMAGE_SIZE);
    uint8_t *payload = &image[HEADER_SIZE];
    for (uint32_t i = 0; i < PAYLOAD_SIZE; ++i) payload[i] = (uint8_t)(i * 7u + minor);
    uint32_t sp = 0x20010000u, reset = slot_base + HEADER_SIZE + 0x101u;
    memcpy(&payload[0], &sp, 4);
    memcpy(&payload[4], &reset, 4);
    launchcore_image_header_t h;
    memset(&h, 0, sizeof(h));
    h.magic = LAUNCHCORE_IMAGE_MAGIC;
    h.header_version = LAUNCHCORE_IMAGE_HEADER_VERSION;
    h.header_size = HEADER_SIZE;
    h.image_size = PAYLOAD_SIZE;
    h.image_crc32 = launchcore_crc32(payload, PAYLOAD_SIZE);
    assert(launchcore_sha256(payload, PAYLOAD_SIZE, h.image_sha256));
    h.version_major = 1u;
    h.version_minor = minor;
    h.image_flags = LAUNCHCORE_IMAGE_FLAG_XIP | extra_flags;
    h.slot_base_addr = slot_base;
    h.vector_table_addr = slot_base + HEADER_SIZE;
    h.entry_addr = reset;
    h.min_bootloader_version = 1u;
    h.header_crc32 = launchcore_image_header_crc(&h);
    if (key != NULL) sign_header(&h, key);
    memcpy(image, &h, sizeof(h));
}

static launchcore_recovery_status_t recovery_install(const uint8_t *image)
{
    assert(launchcore_recovery_install_begin(IMAGE_SIZE) == LAUNCHCORE_RECOVERY_OK);
    assert(launchcore_recovery_install_write(image, IMAGE_SIZE) == LAUNCHCORE_RECOVERY_OK);
    return launchcore_recovery_install_finish();
}

static launchcore_metadata_t metadata(void)
{
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    (void)launchcore_metadata_read_latest(&md);
    return md;
}

static void test_recovery_install(void)
{
    uint8_t image[IMAGE_SIZE];
    uint32_t a = launchcore_slot_base(LAUNCHCORE_SLOT_A);
    trust(&key_old, NULL);

    /* Signed by the trusted key: accepted, slot A pending. */
    make_image(image, a, 1, &key_old, 0);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_OK);
    launchcore_metadata_t md = metadata();
    assert(md.pending_slot == LAUNCHCORE_SLOT_A);

    /* Unsigned: refused, reason UNSIGNED. */
    make_image(image, a, 2, NULL, 0);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);
    md = metadata();
    assert(md.update_reason == LAUNCHCORE_UPDATE_REASON_UNSIGNED);
    assert(launchcore_metadata_slot_state(&md, LAUNCHCORE_SLOT_A) == LAUNCHCORE_SLOT_BAD);

    /* Packaged with --no-sign (flag set, unsigned): refused. */
    make_image(image, a, 3, NULL, LAUNCHCORE_IMAGE_FLAG_NOSIGN);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);

    /* Signed by an untrusted key: refused, reason SIGNATURE. */
    make_image(image, a, 4, &key_rogue, 0);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);
    md = metadata();
    assert(md.update_reason == LAUNCHCORE_UPDATE_REASON_SIGNATURE);

    /* Signature bit flipped (header CRC fixed up): refused. */
    make_image(image, a, 5, &key_old, 0);
    launchcore_image_header_t *h = (launchcore_image_header_t *)image;
    h->signature[10] ^= 0x40u;
    h->header_crc32 = launchcore_image_header_crc(h);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);

    /* A signed field changed after signing (version bump, CRC fixed up). */
    make_image(image, a, 6, &key_old, 0);
    h->version_minor = 99u;
    h->header_crc32 = launchcore_image_header_crc(h);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);

    /* Key id rewritten to another trusted key's id: refused. */
    trust(&key_old, &key_new);
    make_image(image, a, 7, &key_old, 0);
    h->signature_key_id = launchcore_public_key_id(key_new.pk);
    h->header_crc32 = launchcore_image_header_crc(h);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);

    /* Payload changed after signing: the hash no longer matches. */
    make_image(image, a, 8, &key_old, 0);
    image[HEADER_SIZE + 100u] ^= 1u;
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_ERR_BAD_IMAGE);

    /* Signed and NOSIGN together is inconsistent: refused. */
    make_image(image, a, 9, NULL, LAUNCHCORE_IMAGE_FLAG_NOSIGN);
    sign_header(h, &key_old);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);

    /* Restore a good image for the next tests. */
    trust(&key_old, NULL);
    make_image(image, a, 1, &key_old, 0);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_OK);
}

static void test_boot_check(void)
{
    uint8_t image[IMAGE_SIZE];
    uint32_t a = launchcore_slot_base(LAUNCHCORE_SLOT_A);
    launchcore_image_header_t header;
    trust(&key_old, NULL);
    make_image(image, a, 1, &key_old, 0);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_OK);
    launchcore_metadata_t md = metadata();
    /* LAUNCHCORE_VERIFY_AT_BOOT: even a non-pending (confirmed) slot gets the
     * full check, signature included. */
    assert(LAUNCHCORE_VERIFY_AT_BOOT == 1);
    assert(launchcore_boot_check_slot(&md, LAUNCHCORE_SLOT_A, false, &header) == LAUNCHCORE_UPDATE_REASON_NONE);

    /* Flash tampered after install: one payload byte. */
    uint8_t byte;
    assert(launchcore_storage_driver()->read(a + HEADER_SIZE + 50u, &byte, 1) == LAUNCHCORE_STORAGE_OK);
    byte ^= 0x80u;
    assert(launchcore_storage_driver()->write(a + HEADER_SIZE + 50u, &byte, 1) == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_boot_check_slot(&md, LAUNCHCORE_SLOT_A, false, &header) == LAUNCHCORE_UPDATE_REASON_CRC32);
    byte ^= 0x80u;
    assert(launchcore_storage_driver()->write(a + HEADER_SIZE + 50u, &byte, 1) == LAUNCHCORE_STORAGE_OK);

    /* The bootloader's keys changed (rotation without this image re-signed). */
    trust(&key_new, NULL);
    assert(launchcore_boot_check_slot(&md, LAUNCHCORE_SLOT_A, false, &header) == LAUNCHCORE_UPDATE_REASON_SIGNATURE);
    trust(&key_old, NULL);
    assert(launchcore_boot_check_slot(&md, LAUNCHCORE_SLOT_A, false, &header) == LAUNCHCORE_UPDATE_REASON_NONE);

    /* An unsigned image written straight to the slot (e.g. over SWD/QSPI). */
    make_image(image, a, 1, NULL, 0);
    assert(launchcore_storage_driver()->erase(a, 0x1000u) == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_storage_driver()->write(a, image, IMAGE_SIZE) == LAUNCHCORE_STORAGE_OK);
    memcpy(md.slot_a_hash, ((launchcore_image_header_t *)image)->image_sha256, 32);
    assert(launchcore_boot_check_slot(&md, LAUNCHCORE_SLOT_A, false, &header) == LAUNCHCORE_UPDATE_REASON_UNSIGNED);
}

static void test_staged_install(void)
{
    const launchcore_storage_layout_t *layout = launchcore_storage_driver()->layout();
    uint32_t a = launchcore_slot_base(LAUNCHCORE_SLOT_A);
    uint8_t good[IMAGE_SIZE], staged[IMAGE_SIZE], slot[IMAGE_SIZE];
    trust(&key_old, NULL);
    make_image(good, a, 1, &key_old, 0);
    assert(recovery_install(good) == LAUNCHCORE_RECOVERY_OK);

    const struct {
        const test_key_t *key;
        uint32_t flags;
        launchcore_app_install_status_t expected;
        launchcore_update_reason_t reason;
    } cases[] = {
        {NULL, 0u, LAUNCHCORE_APP_INSTALL_REJECTED, LAUNCHCORE_UPDATE_REASON_UNSIGNED},
        {NULL, LAUNCHCORE_IMAGE_FLAG_NOSIGN, LAUNCHCORE_APP_INSTALL_REJECTED, LAUNCHCORE_UPDATE_REASON_UNSIGNED},
        {&key_rogue, 0u, LAUNCHCORE_APP_INSTALL_REJECTED, LAUNCHCORE_UPDATE_REASON_SIGNATURE},
        {&key_old, 0u, LAUNCHCORE_APP_INSTALL_READY, LAUNCHCORE_UPDATE_REASON_NONE},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        make_image(staged, a, 20u + (uint32_t)i, cases[i].key, cases[i].flags);
        assert(launchcore_storage_driver()->erase(layout->app_staging_base, 0x1000u) == LAUNCHCORE_STORAGE_OK);
        assert(launchcore_storage_driver()->write(layout->app_staging_base, staged, IMAGE_SIZE) ==
            LAUNCHCORE_STORAGE_OK);
        launchcore_metadata_t md = metadata();
        md.flags |= LAUNCHCORE_METADATA_FLAG_APP_INSTALL_PENDING;
        md.update_slot = LAUNCHCORE_SLOT_A;
        md.staged_app_addr = layout->app_staging_base;
        md.staged_app_size = IMAGE_SIZE;
        md.staged_app_version = 1u;
        memcpy(md.staged_app_hash, ((launchcore_image_header_t *)staged)->image_sha256, 32);
        assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
        assert(launchcore_install_staged_application(&md) == cases[i].expected);
        assert(md.update_reason == cases[i].reason);
        assert(launchcore_storage_driver()->read(a, slot, IMAGE_SIZE) == LAUNCHCORE_STORAGE_OK);
        /* A refused image never touches the slot. */
        assert(memcmp(slot, cases[i].expected == LAUNCHCORE_APP_INSTALL_READY ? staged : good, IMAGE_SIZE) == 0);
    }
}

static void test_application_precheck(void)
{
    uint8_t image[IMAGE_SIZE];
    launchcore_image_header_t *h = (launchcore_image_header_t *)image;
    make_image(image, 0u, 1, NULL, 0);
    assert(launchcore_image_check_signing_policy(h) == LAUNCHCORE_IMAGE_ERR_UNSIGNED);
    make_image(image, 0u, 1, NULL, LAUNCHCORE_IMAGE_FLAG_NOSIGN);
    assert(launchcore_image_check_signing_policy(h) == LAUNCHCORE_IMAGE_ERR_UNSIGNED);
    make_image(image, 0u, 1, &key_rogue, 0);
    assert(launchcore_image_check_signing_policy(h) == LAUNCHCORE_IMAGE_OK); /* flags only */
    h->signature_key_id = 0u;
    assert(launchcore_image_check_signing_policy(h) == LAUNCHCORE_IMAGE_ERR_SIGNATURE);
}

/* ---- bootloader-update bundles ------------------------------------------- */

static uint8_t bootloader_bytes[3000];

static void sign_bootloader(uint8_t sig[64], const test_key_t *key, const uint8_t sha[32], uint32_t version,
    uint32_t size)
{
    uint8_t msg[LAUNCHCORE_SIGNING_BOOTLOADER_MESSAGE_SIZE];
    launchcore_signing_domain(msg, LAUNCHCORE_SIGNING_DOMAIN_BOOTLOADER);
    memcpy(&msg[16], sha, 32);
    for (unsigned int i = 0; i < 4u; ++i) msg[48u + i] = (uint8_t)(version >> (8u * i));
    for (unsigned int i = 0; i < 4u; ++i) msg[52u + i] = (uint8_t)(size >> (8u * i));
    crypto_ed25519_sign(sig, key->sk, msg, sizeof(msg));
}

static launchcore_bootloader_update_manifest_t stage_bootloader(uint8_t fill, uint32_t version, const test_key_t *key)
{
    const launchcore_storage_layout_t *layout = launchcore_storage_driver()->layout();
    memset(bootloader_bytes, fill, sizeof(bootloader_bytes));
    assert(launchcore_storage_driver()->erase(layout->bootloader_staging_base, 0x1000u) == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_storage_driver()->write(layout->bootloader_staging_base, bootloader_bytes,
        sizeof(bootloader_bytes)) == LAUNCHCORE_STORAGE_OK);
    launchcore_bootloader_update_manifest_t m;
    memset(&m, 0, sizeof(m));
    m.magic = LAUNCHCORE_BOOTLOADER_UPDATE_MAGIC;
    m.version = LAUNCHCORE_BOOTLOADER_UPDATE_VERSION;
    m.size = sizeof(m);
    m.bootloader_image_addr = layout->bootloader_staging_base;
    m.bootloader_image_size = sizeof(bootloader_bytes);
    m.bootloader_crc32 = launchcore_crc32(bootloader_bytes, sizeof(bootloader_bytes));
    assert(launchcore_sha256(bootloader_bytes, sizeof(bootloader_bytes), m.bootloader_sha256));
    m.required_new_bootloader_version = version;
    if (key != NULL) {
        sign_bootloader(m.bootloader_signature, key, m.bootloader_sha256, version, sizeof(bootloader_bytes));
        m.bootloader_signature_size = 64u;
    }
    m.manifest_crc32 = launchcore_bootloader_update_manifest_crc(&m);
    return m;
}

static void refresh(launchcore_bootloader_update_manifest_t *m)
{
    m->manifest_crc32 = launchcore_bootloader_update_manifest_crc(m);
}

static void test_bootloader_bundles(void)
{
    trust(&key_old, NULL);
    launchcore_bootloader_update_manifest_t m = stage_bootloader(0x11, 5u, &key_old);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_OK);

    /* Unsigned bundle: refused. */
    m = stage_bootloader(0x12, 5u, NULL);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);
    /* Untrusted key. */
    m = stage_bootloader(0x13, 5u, &key_rogue);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);
    /* Signature bit flipped. */
    m = stage_bootloader(0x14, 5u, &key_old);
    m.bootloader_signature[3] ^= 1u;
    refresh(&m);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);
    /* The version is signed: a re-labelled (rollback) version is refused. */
    m = stage_bootloader(0x15, 5u, &key_old);
    m.required_new_bootloader_version = 9u;
    refresh(&m);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);
    /* Truncated signature length. */
    m = stage_bootloader(0x16, 5u, &key_old);
    m.bootloader_signature_size = 32u;
    refresh(&m);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);
    /* An image signature is not a bootloader signature (domain separation). */
    m = stage_bootloader(0x17, 5u, NULL);
    uint8_t image_msg[LAUNCHCORE_SIGNING_IMAGE_MESSAGE_SIZE];
    memset(image_msg, 0, sizeof(image_msg));
    crypto_ed25519_sign(m.bootloader_signature, key_old.sk, image_msg, sizeof(image_msg));
    m.bootloader_signature_size = 64u;
    refresh(&m);
    assert(launchcore_bootloader_update_verify_staged(&m) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);
}

/* Rotation: the old bootloader trusts key_old. A transition bundle carries a
 * bootloader that trusts key_new, signed with key_old. After it is installed,
 * only key_new images and bundles are accepted. */
static void test_key_rotation(void)
{
    uint8_t image[IMAGE_SIZE];
    uint32_t a = launchcore_slot_base(LAUNCHCORE_SLOT_A);

    trust(&key_old, NULL); /* running (old) bootloader */
    launchcore_bootloader_update_manifest_t transition = stage_bootloader(0x21, 6u, &key_old);
    assert(launchcore_bootloader_update_verify_staged(&transition) == LAUNCHCORE_BOOTLOADER_UPDATE_OK);
    launchcore_bootloader_update_manifest_t early = stage_bootloader(0x22, 6u, &key_new);
    assert(launchcore_bootloader_update_verify_staged(&early) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);
    make_image(image, a, 30, &key_new, 0);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);

    trust(&key_new, NULL); /* new bootloader, old key revoked */
    make_image(image, a, 31, &key_new, 0);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_OK);
    make_image(image, a, 32, &key_old, 0);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_ERR_SIGNATURE);
    launchcore_bootloader_update_manifest_t replay = stage_bootloader(0x21, 6u, &key_old);
    assert(launchcore_bootloader_update_verify_staged(&replay) == LAUNCHCORE_BOOTLOADER_UPDATE_ERR_SIGNATURE);

    trust(&key_new, &key_old); /* grace period: a bootloader that trusts both */
    make_image(image, a, 33, &key_old, 0);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_OK);
    make_image(image, a, 34, &key_new, 0);
    assert(recovery_install(image) == LAUNCHCORE_RECOVERY_OK);
}

static void write_slot(launchcore_slot_id_t slot, const uint8_t *image)
{
    uint32_t base = launchcore_slot_base(slot);
    assert(launchcore_storage_driver()->erase(base, 0x1000u) == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_storage_driver()->write(base, image, IMAGE_SIZE) == LAUNCHCORE_STORAGE_OK);
}

/* The real bootloader main(): a confirmed slot that stops verifying is marked
 * bad and the other slot boots; with neither valid, recovery runs. */
static void test_boot_fallback(void)
{
    uint8_t image_a[IMAGE_SIZE], image_b[IMAGE_SIZE];
    uint32_t a = launchcore_slot_base(LAUNCHCORE_SLOT_A), b = launchcore_slot_base(LAUNCHCORE_SLOT_B);
    trust(&key_old, NULL);
    make_image(image_a, a, 40, &key_old, 0);
    make_image(image_b, b, 41, &key_old, 0);
    write_slot(LAUNCHCORE_SLOT_A, image_a);
    write_slot(LAUNCHCORE_SLOT_B, image_b);
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    (void)launchcore_metadata_read_latest(&md);
    md.flags = 0u;
    md.pending_slot = LAUNCHCORE_SLOT_NONE;
    md.update_slot = LAUNCHCORE_SLOT_NONE;
    md.active_slot = LAUNCHCORE_SLOT_A;
    md.confirmed_slot = LAUNCHCORE_SLOT_A;
    launchcore_metadata_set_slot_state(&md, LAUNCHCORE_SLOT_A, LAUNCHCORE_SLOT_CONFIRMED);
    launchcore_metadata_set_slot_state(&md, LAUNCHCORE_SLOT_B, LAUNCHCORE_SLOT_VALID_ROLLBACK);
    memcpy(md.slot_a_hash, ((launchcore_image_header_t *)image_a)->image_sha256, 32);
    memcpy(md.slot_b_hash, ((launchcore_image_header_t *)image_b)->image_sha256, 32);
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);

    jumped_to = 0u;
    (void)launchcore_test_bootloader_main();
    assert(jumped_to == a + HEADER_SIZE);

    /* Slot A re-written with an image signed by an untrusted key. */
    make_image(image_a, a, 42, &key_rogue, 0);
    write_slot(LAUNCHCORE_SLOT_A, image_a);
    jumped_to = 0u;
    (void)launchcore_test_bootloader_main();
    assert(jumped_to == b + HEADER_SIZE);
    md = metadata();
    assert(launchcore_metadata_slot_state(&md, LAUNCHCORE_SLOT_A) == LAUNCHCORE_SLOT_BAD);
    assert(md.update_reason == LAUNCHCORE_UPDATE_REASON_SIGNATURE);

    /* Slot B replaced by an unsigned image too: nothing boots (recovery). */
    make_image(image_b, b, 43, NULL, 0);
    write_slot(LAUNCHCORE_SLOT_B, image_b);
    jumped_to = 0u;
    (void)launchcore_test_bootloader_main();
    assert(jumped_to == 0u);
}

int main(void)
{
#if LAUNCHCORE_TEST_HWCRC
    fake_crc_power_on_reset();
    fake_crc.require_lock = true;
    assert(launchcore_crc32("123456789", 9u) == LAUNCHCORE_CRC32_CHECK_VALUE);
    assert(launchcore_crc32_hardware_active());
#endif
    assert(launchcore_signing_mode() == LAUNCHCORE_SIGNING_MODE_ED25519);
    /* Application-side bundle pre-check (bundle_update.c). */
    assert(launchcore_bootloader_signature_size_ok(64u) && !launchcore_bootloader_signature_size_ok(0u));
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
    make_key(&key_old, 0x01);
    make_key(&key_new, 0x02);
    make_key(&key_rogue, 0x03);

    test_recovery_install();
    test_boot_check();
    test_staged_install();
    test_application_precheck();
    test_bootloader_bundles();
    test_key_rotation();
    test_boot_fallback();
#if LAUNCHCORE_TEST_HWCRC
    assert(launchcore_crc32_hardware_active() && fake_crc.writes32 > 10000u);
    assert(fake_crc.errors_no_clock == 0u && fake_crc.errors_unlocked == 0u &&
           fake_crc.errors_undocumented == 0u && fake_crc.lock_depth == 0u);
#endif
    puts("signing: ok");
    return 0;
}
