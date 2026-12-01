/*
 * The bootloader adopts an image written to Slot A outside the update protocol
 * (factory or SWD flash over existing metadata) as a PENDING trial, and only
 * an image that passes every boot check. Runs the real boot flow
 * (bootloader/src/main.c as launchcore_test_bootloader_main()) against the RAM
 * mock storage, on a signing build (Ed25519, throwaway test keys) and on a
 * no-sign build (integrity checks only).
 *
 *   - factory flash over a stale higher-sequence record in metadata1
 *     (DAQ, 2026-11-30): boots the new image as pending, confirm completes it
 *   - SWD app-only flash of a valid image: pending, then confirmed
 *   - unsigned / foreign-key / corrupt / wrong-slot image: never adopted,
 *     slot rejected, recovery
 *   - power loss during the adoption record: the older record stands and the
 *     next boot adopts again
 *   - a trial that never confirms: rejected after max_boot_attempts and not
 *     adopted again; a different image is
 *   - an erase reported as failed after it erased (DAQ): metadata0 blank,
 *     metadata1 intact, recovery; adopted once erases work
 *   - blank metadata keeps meaning "wait in recovery" (H7 factory flow)
 *   - update / recovery flags, another pending slot: no adoption
 */
#include "launchcore/boot.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/recovery.h"
#include "launchcore/signing.h"
#include "launchcore/storage.h"
#include "launchcore/update.h"
#include "launchcore/update_status.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#if LAUNCHCORE_SIGNING
#include "monocypher-ed25519.h"
#endif

#define HEADER_SIZE 0x200u
#define PAYLOAD_SIZE 700u
#define IMAGE_SIZE (HEADER_SIZE + PAYLOAD_SIZE)

int launchcore_test_bootloader_main(void);
void platform_system_reset(void) {}
void platform_early_init(void) {}
void platform_clock_init(void) {}
void platform_external_ram_init(void) {}
void platform_external_flash_init(void) {}

static uint32_t jumped_to;
static unsigned holds;
void launchcore_jump_to_image(uint32_t vector_table_addr) { jumped_to = vector_table_addr; }
/* On target the hold never returns; count it so a test sees recovery. */
void launchcore_recovery_hold(void) { ++holds; }

/* ---- storage: the RAM mock, with a torn metadata write on demand ---- */
extern const launchcore_storage_driver_t launchcore_storage_mock_driver;
static int tear_metadata_write; /* >0: the Nth metadata write stops halfway */
static unsigned metadata_writes;

static bool is_metadata(uint32_t addr)
{
    const launchcore_storage_layout_t *l = launchcore_storage_mock_driver.layout();
    return (addr >= l->metadata0_base && addr < l->metadata0_base + l->metadata_size) ||
           (addr >= l->metadata1_base && addr < l->metadata1_base + l->metadata_size);
}

static launchcore_storage_status_t tear_write(uint32_t addr, const void *data, uint32_t len)
{
    if (is_metadata(addr)) {
        ++metadata_writes;
        if (tear_metadata_write > 0 && --tear_metadata_write == 0) {
            (void)launchcore_storage_mock_driver.write(addr, data, len / 2u);
            return LAUNCHCORE_STORAGE_ERR_WRITE; /* power lost mid-record */
        }
    }
    return launchcore_storage_mock_driver.write(addr, data, len);
}

/* A driver whose erase reports failure after erasing (the DAQ bootloader's
 * ICACHE wait timing out after a successful page erase, 2026-11-30). */
static bool erase_reports_failure;
static launchcore_storage_status_t failing_erase(uint32_t addr, uint32_t len)
{
    launchcore_storage_status_t status = launchcore_storage_mock_driver.erase(addr, len);
    return erase_reports_failure && is_metadata(addr) ? LAUNCHCORE_STORAGE_ERR_ERASE : status;
}

static launchcore_storage_driver_t driver;

/* ---- images ---- */
#if LAUNCHCORE_SIGNING
typedef struct {
    uint8_t sk[64];
    uint8_t pk[32];
} test_key_t;
static test_key_t key_team, key_foreign;
static launchcore_public_key_t table[1];

const launchcore_public_key_t *launchcore_signing_public_keys(size_t *count)
{
    *count = 1u;
    return table;
}

static void make_key(test_key_t *key, uint8_t fill)
{
    uint8_t seed[32]; /* TEST ONLY */
    memset(seed, fill, sizeof(seed));
    crypto_ed25519_key_pair(key->sk, key->pk, seed);
}
#endif

enum signer { SIGN_TEAM, SIGN_FOREIGN, SIGN_NONE };

static void make_image(uint8_t image[IMAGE_SIZE], uint32_t slot_base, uint32_t minor, enum signer signer)
{
    memset(image, 0, IMAGE_SIZE);
    uint8_t *payload = &image[HEADER_SIZE];
    for (uint32_t i = 0; i < PAYLOAD_SIZE; ++i) payload[i] = (uint8_t)(i * 5u + minor);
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
    h.image_flags = LAUNCHCORE_IMAGE_FLAG_XIP;
    h.slot_base_addr = slot_base;
    h.vector_table_addr = slot_base + HEADER_SIZE;
    h.entry_addr = reset;
    h.min_bootloader_version = 1u;
#if LAUNCHCORE_SIGNING
    if (signer != SIGN_NONE) {
        const test_key_t *key = signer == SIGN_TEAM ? &key_team : &key_foreign;
        h.image_flags |= LAUNCHCORE_IMAGE_FLAG_SIGNED;
        h.signature_key_id = launchcore_public_key_id(key->pk);
        uint8_t message[LAUNCHCORE_SIGNING_IMAGE_MESSAGE_SIZE];
        launchcore_signing_image_message(&h, message);
        crypto_ed25519_sign(h.signature, key->sk, message, sizeof(message));
    }
#else
    (void)signer;
#endif
    h.header_crc32 = launchcore_image_header_crc(&h);
    memcpy(image, &h, sizeof(h));
}

static const uint8_t *image_hash(const uint8_t *image)
{
    return ((const launchcore_image_header_t *)image)->image_sha256;
}

/* A programmer writing the slot (SWD/factory): erase, then program. */
static void flash_slot_a(const uint8_t *image)
{
    uint32_t a = launchcore_slot_base(LAUNCHCORE_SLOT_A);
    assert(launchcore_storage_driver()->erase(a, 0x1000u) == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_storage_driver()->write(a, image, IMAGE_SIZE) == LAUNCHCORE_STORAGE_OK);
}

/* ---- metadata ---- */
static const launchcore_storage_layout_t *layout(void) { return launchcore_storage_driver()->layout(); }

static void erase_metadata(void)
{
    assert(launchcore_storage_driver()->erase(layout()->metadata0_base, layout()->metadata_size) == 0);
    assert(launchcore_storage_driver()->erase(layout()->metadata1_base, layout()->metadata_size) == 0);
}

/* A raw record as a programmer (factory image) or an older firmware left it. */
static void put_record(uint32_t page, uint32_t sequence, const uint8_t *hash)
{
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    md.sequence = sequence;
    md.active_slot = LAUNCHCORE_SLOT_A;
    md.confirmed_slot = LAUNCHCORE_SLOT_A;
    md.slot_a_state = LAUNCHCORE_SLOT_CONFIRMED;
    md.max_boot_attempts = 3u;
    memcpy(md.slot_a_hash, hash, 32);
    md.metadata_crc32 = launchcore_metadata_crc(&md);
    assert(launchcore_storage_driver()->erase(page, layout()->metadata_size) == 0);
    assert(launchcore_storage_driver()->write(page, &md, sizeof(md)) == 0);
}

static launchcore_metadata_t latest(void)
{
    launchcore_metadata_t md;
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    return md;
}

static bool record_at(uint32_t page, launchcore_metadata_t *out)
{
    assert(launchcore_storage_driver()->read(page, out, sizeof(*out)) == LAUNCHCORE_STORAGE_OK);
    return launchcore_metadata_is_valid(out);
}

static uint32_t boot(void)
{
    jumped_to = 0u;
    holds = 0u;
    assert(launchcore_test_bootloader_main() == 0);
    /* Host jumps return, then main() falls through to the hold; on target
     * either the application runs or the bootloader holds. */
    assert(jumped_to != 0u || holds != 0u);
    return jumped_to;
}

static uint32_t entry(void) { return launchcore_slot_base(LAUNCHCORE_SLOT_A) + HEADER_SIZE; }

/* A confirmed board running image `minor`, as the factory leaves it. */
static void confirmed_board(uint8_t image[IMAGE_SIZE], uint32_t minor)
{
    erase_metadata();
    make_image(image, launchcore_slot_base(LAUNCHCORE_SLOT_A), minor, SIGN_TEAM);
    flash_slot_a(image);
    put_record(layout()->metadata0_base, 1u, image_hash(image));
    assert(boot() == entry());
}

static void assert_pending_trial(const uint8_t *image, uint8_t attempts)
{
    launchcore_metadata_t md = latest();
    assert(md.pending_slot == LAUNCHCORE_SLOT_A);
    assert(launchcore_metadata_slot_state(&md, LAUNCHCORE_SLOT_A) == LAUNCHCORE_SLOT_PENDING);
    assert(memcmp(md.slot_a_hash, image_hash(image), 32) == 0);
    assert(md.boot_attempts == attempts);
    assert(md.update_result == LAUNCHCORE_UPDATE_RESULT_VALIDATED);
}

static void assert_confirmed(const uint8_t *image)
{
    launchcore_metadata_t md = latest();
    assert(md.pending_slot == LAUNCHCORE_SLOT_NONE && md.confirmed_slot == LAUNCHCORE_SLOT_A);
    assert(launchcore_metadata_slot_state(&md, LAUNCHCORE_SLOT_A) == LAUNCHCORE_SLOT_CONFIRMED);
    assert(memcmp(md.slot_a_hash, image_hash(image), 32) == 0);
}

/* DAQ, 2026-11-30: the factory image's sequence-1 record in metadata0 loses to
 * a sequence-174 record for the previous image left in metadata1. */
static void test_factory_flash_over_stale_metadata(void)
{
    uint8_t old_image[IMAGE_SIZE], image[IMAGE_SIZE];
    uint32_t a = launchcore_slot_base(LAUNCHCORE_SLOT_A);
    erase_metadata();
    make_image(old_image, a, 1, SIGN_TEAM);
    make_image(image, a, 2, SIGN_TEAM);
    put_record(layout()->metadata1_base, 174u, image_hash(old_image));
    /* The factory flash: slot A and a sequence-1 record in metadata0 only. */
    flash_slot_a(image);
    put_record(layout()->metadata0_base, 1u, image_hash(image));
    assert(latest().sequence == 174u); /* the stale record wins */

    assert(boot() == entry());
    assert_pending_trial(image, 1u);
    launchcore_metadata_t md = latest();
    assert(md.sequence == 176u); /* 175: adoption, 176: first trial boot */
    assert(md.confirmed_slot == LAUNCHCORE_SLOT_NONE); /* the old image is gone */
    assert(md.slot_a_version == ((1u << 24) | (2u << 16)));

    assert(launchcore_confirm_boot() == LAUNCHCORE_OK);
    assert_confirmed(image);
    /* Both pages hold valid records afterwards (journal intact). */
    launchcore_metadata_t m0, m1;
    assert(record_at(layout()->metadata0_base, &m0) && record_at(layout()->metadata1_base, &m1));
    assert((m0.sequence == 177u) != (m1.sequence == 177u));
    /* Later boots run the confirmed image without writing metadata. */
    assert(boot() == entry());
    assert(latest().sequence == 177u);
}

/* The DAQ readback (metadata0 blank, metadata1 still the stale record) is
 * what a commit leaves when the storage driver reports an erase as failed
 * after erasing: nothing is lost (the journal's other page stands), the
 * bootloader holds in recovery, and once erases work the image is adopted. */
static void test_erase_failure_leaves_metadata0_blank(void)
{
    uint8_t old_image[IMAGE_SIZE], image[IMAGE_SIZE];
    uint32_t a = launchcore_slot_base(LAUNCHCORE_SLOT_A);
    erase_metadata();
    make_image(old_image, a, 5, SIGN_TEAM);
    make_image(image, a, 6, SIGN_TEAM);
    put_record(layout()->metadata1_base, 174u, image_hash(old_image));
    flash_slot_a(image);
    put_record(layout()->metadata0_base, 1u, image_hash(image));

    erase_reports_failure = true;
    assert(boot() == 0u); /* held in recovery */
    erase_reports_failure = false;
    launchcore_metadata_t m0, m1;
    assert(!record_at(layout()->metadata0_base, &m0));
    uint8_t blank[64];
    assert(launchcore_storage_driver()->read(layout()->metadata0_base, blank, sizeof(blank)) == 0);
    for (size_t i = 0; i < sizeof(blank); ++i) assert(blank[i] == 0xFFu); /* erased, never written */
    assert(record_at(layout()->metadata1_base, &m1) && m1.sequence == 174u);
    assert(memcmp(m1.slot_a_hash, image_hash(old_image), 32) == 0);

    assert(boot() == entry());
    assert_pending_trial(image, 1u);
}

/* The same boot when the flash also cleared metadata1 (the fixed factory
 * flash): the factory record stands, nothing to adopt. */
static void test_factory_flash_with_metadata_erased(void)
{
    uint8_t image[IMAGE_SIZE];
    erase_metadata();
    make_image(image, launchcore_slot_base(LAUNCHCORE_SLOT_A), 3, SIGN_TEAM);
    flash_slot_a(image);
    put_record(layout()->metadata0_base, 1u, image_hash(image));
    metadata_writes = 0u;
    assert(boot() == entry());
    assert(metadata_writes == 0u);
    assert_confirmed(image);
}

static void test_swd_app_flash(void)
{
    uint8_t image[IMAGE_SIZE], next[IMAGE_SIZE];
    confirmed_board(image, 10);
    make_image(next, launchcore_slot_base(LAUNCHCORE_SLOT_A), 11, SIGN_TEAM);
    flash_slot_a(next);
    assert(boot() == entry());
    assert_pending_trial(next, 1u);
    assert(launchcore_confirm_boot() == LAUNCHCORE_OK);
    assert_confirmed(next);

    /* An older version is adopted too (rollbacks are allowed). */
    flash_slot_a(image);
    assert(boot() == entry());
    assert_pending_trial(image, 1u);
    assert(launchcore_confirm_boot() == LAUNCHCORE_OK);
    assert_confirmed(image);
}

static void expect_refused(const uint8_t *image, launchcore_update_reason_t reason)
{
    launchcore_metadata_t before = latest();
    flash_slot_a(image);
    assert(boot() == 0u); /* held in recovery */
    launchcore_metadata_t md = latest();
    assert(md.pending_slot == LAUNCHCORE_SLOT_NONE);
    assert(memcmp(md.slot_a_hash, before.slot_a_hash, 32) == 0); /* never adopted */
#if LAUNCHCORE_VERIFY_AT_BOOT
    assert(launchcore_metadata_slot_state(&md, LAUNCHCORE_SLOT_A) == LAUNCHCORE_SLOT_BAD);
    assert(md.update_reason == reason);
#else
    (void)reason;
#endif
    /* Still refused on the next boot, and never adopted. */
    assert(boot() == 0u);
    assert(latest().pending_slot == LAUNCHCORE_SLOT_NONE);
}

/* After a refused image, re-flashing the previous good image (the one the
 * record still names) brings the board back without a recovery link. */
static void expect_refused_then_restored(const uint8_t *good, const uint8_t *bad,
    launchcore_update_reason_t reason)
{
    expect_refused(bad, reason);
    flash_slot_a(good);
    assert(boot() == entry());
#if LAUNCHCORE_VERIFY_AT_BOOT
    assert_pending_trial(good, 1u); /* the slot was marked bad: a new trial */
    assert(launchcore_confirm_boot() == LAUNCHCORE_OK);
#endif
    assert_confirmed(good);
}

static void test_bad_images_go_to_recovery(void)
{
    uint8_t image[IMAGE_SIZE], bad[IMAGE_SIZE];
    uint32_t a = launchcore_slot_base(LAUNCHCORE_SLOT_A);
#if LAUNCHCORE_SIGNING
    confirmed_board(image, 20);
    make_image(bad, a, 21, SIGN_NONE);
    expect_refused_then_restored(image, bad, LAUNCHCORE_UPDATE_REASON_UNSIGNED);

    confirmed_board(image, 20);
    make_image(bad, a, 22, SIGN_FOREIGN);
    expect_refused_then_restored(image, bad, LAUNCHCORE_UPDATE_REASON_SIGNATURE);

    /* Signed field changed after signing (CRC fixed up). */
    confirmed_board(image, 20);
    make_image(bad, a, 23, SIGN_TEAM);
    ((launchcore_image_header_t *)bad)->version_minor = 99u;
    ((launchcore_image_header_t *)bad)->header_crc32 = launchcore_image_header_crc((launchcore_image_header_t *)bad);
    expect_refused(bad, LAUNCHCORE_UPDATE_REASON_SIGNATURE);
#endif
    /* Corrupt payload (CRC and SHA-256 no longer match). */
    confirmed_board(image, 20);
    make_image(bad, a, 24, SIGN_TEAM);
    bad[HEADER_SIZE + 123u] ^= 0x10u;
    expect_refused_then_restored(image, bad, LAUNCHCORE_UPDATE_REASON_CRC32);
#if LAUNCHCORE_VERIFY_AT_BOOT
    /* A corrupt copy of the confirmed image itself (same header hash), then
     * a good copy: the good copy gets a new trial. (Without verify-at-boot a
     * confirmed slot's payload is not checked, as before.) */
    confirmed_board(image, 20);
    memcpy(bad, image, IMAGE_SIZE);
    bad[HEADER_SIZE + 77u] ^= 0x01u;
    expect_refused_then_restored(image, bad, LAUNCHCORE_UPDATE_REASON_CRC32);
#endif

    /* Linked for the other slot. */
    confirmed_board(image, 20);
    make_image(bad, launchcore_slot_base(LAUNCHCORE_SLOT_B), 25, SIGN_TEAM);
    expect_refused(bad, LAUNCHCORE_UPDATE_REASON_SLOT_MISMATCH);
}

/* A power cut while the adoption record is written: the torn page fails its
 * CRC, the older record stands, and the next boot adopts again. */
static void test_power_loss_during_adoption(void)
{
    uint8_t image[IMAGE_SIZE], next[IMAGE_SIZE];
    confirmed_board(image, 30);
    make_image(next, launchcore_slot_base(LAUNCHCORE_SLOT_A), 31, SIGN_TEAM);
    flash_slot_a(next);
    uint32_t sequence = latest().sequence;

    tear_metadata_write = 1; /* the adoption record */
    (void)boot(); /* on hardware the board resets here; the test just reboots */
    tear_metadata_write = 0;
    launchcore_metadata_t m0, m1;
    bool v0 = record_at(layout()->metadata0_base, &m0), v1 = record_at(layout()->metadata1_base, &m1);
    assert(v0 || v1); /* never both pages lost */

    /* Power lost during the first trial-attempt record instead. */
    erase_metadata();
    put_record(layout()->metadata0_base, sequence, image_hash(image));
    tear_metadata_write = 2;
    (void)boot();
    tear_metadata_write = 0;
    launchcore_metadata_t md = latest();
    assert(md.pending_slot == LAUNCHCORE_SLOT_A && md.boot_attempts == 0u); /* adopted, not yet started */

    assert(boot() == entry());
    assert_pending_trial(next, 1u);
    assert(launchcore_confirm_boot() == LAUNCHCORE_OK);
    assert_confirmed(next);

    /* And from the very first tear: reboot adopts. */
    confirmed_board(image, 30);
    flash_slot_a(next);
    tear_metadata_write = 1;
    (void)boot();
    tear_metadata_write = 0;
    assert(boot() == entry());
    assert_pending_trial(next, 1u);
}

/* An adopted image that never confirms gets max_boot_attempts trial boots,
 * is then rejected, and is not adopted again: no boot loop. */
static void test_unconfirmed_trial_is_bounded(void)
{
    uint8_t image[IMAGE_SIZE], next[IMAGE_SIZE], third[IMAGE_SIZE];
    confirmed_board(image, 40);
    make_image(next, launchcore_slot_base(LAUNCHCORE_SLOT_A), 41, SIGN_TEAM);
    flash_slot_a(next);
    for (uint8_t attempt = 1u; attempt <= 3u; ++attempt) {
        assert(boot() == entry());
        assert_pending_trial(next, attempt);
    }
    assert(boot() == 0u); /* attempts used up: rejected, recovery */
    launchcore_metadata_t md = latest();
    assert(launchcore_metadata_slot_state(&md, LAUNCHCORE_SLOT_A) == LAUNCHCORE_SLOT_BAD);
    assert(md.update_reason == LAUNCHCORE_UPDATE_REASON_NOT_CONFIRMED);
    uint32_t sequence = md.sequence;
    for (int i = 0; i < 3; ++i) assert(boot() == 0u);
    assert(latest().sequence == sequence); /* holds without rewriting metadata */

    assert(latest().flags & LAUNCHCORE_METADATA_FLAG_SLOT_A_TRIAL_FAILED);
    /* Reflashing the image whose trial failed does not revive it... */
    flash_slot_a(next);
    assert(boot() == 0u);
    /* ...a different image is adopted. */
    make_image(third, launchcore_slot_base(LAUNCHCORE_SLOT_A), 42, SIGN_TEAM);
    flash_slot_a(third);
    assert(boot() == entry());
    assert_pending_trial(third, 1u);
    assert((latest().flags & LAUNCHCORE_METADATA_FLAG_SLOT_A_TRIAL_FAILED) == 0u);
    assert(launchcore_confirm_boot() == LAUNCHCORE_OK);
    assert_confirmed(third);
}

static void test_no_adoption_cases(void)
{
    uint8_t image[IMAGE_SIZE], next[IMAGE_SIZE];
    uint32_t a = launchcore_slot_base(LAUNCHCORE_SLOT_A);
    make_image(next, a, 51, SIGN_TEAM);

    /* Blank metadata: wait in recovery (the H7 factory flow erases metadata so
     * the bootloader waits for the LCRP install). */
    erase_metadata();
    flash_slot_a(next);
    metadata_writes = 0u;
    assert(boot() == 0u);
    assert(metadata_writes == 0u);

    /* The application asked for recovery. */
    confirmed_board(image, 50);
    launchcore_metadata_t md = latest();
    md.flags |= LAUNCHCORE_METADATA_FLAG_RECOVERY_REQUESTED;
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
    flash_slot_a(next);
    assert(boot() == 0u);
    assert(memcmp(latest().slot_a_hash, image_hash(image), 32) == 0);

    /* An update owns slot A (state WRITING). */
    confirmed_board(image, 50);
    md = latest();
    launchcore_metadata_set_slot_state(&md, LAUNCHCORE_SLOT_A, LAUNCHCORE_SLOT_WRITING);
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
    flash_slot_a(next);
    (void)boot();
    assert(memcmp(latest().slot_a_hash, image_hash(image), 32) == 0);

    /* Another slot is on trial. */
    confirmed_board(image, 50);
    md = latest();
    md.pending_slot = LAUNCHCORE_SLOT_B;
    launchcore_metadata_set_slot_state(&md, LAUNCHCORE_SLOT_B, LAUNCHCORE_SLOT_PENDING);
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
    md = latest();
    assert(launchcore_adopt_flashed_image(&md) == LAUNCHCORE_ADOPT_NONE);

    /* A reverse delta for the replaced image is dropped on adoption. */
    confirmed_board(image, 50);
    md = latest();
    md.flags |= LAUNCHCORE_METADATA_FLAG_DELTA_ROLLBACK_AVAILABLE;
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
    flash_slot_a(next);
    assert(boot() == entry());
    assert((latest().flags & LAUNCHCORE_METADATA_FLAG_DELTA_ROLLBACK_AVAILABLE) == 0u);

    /* The same image is never re-adopted (no metadata write on a normal boot). */
    assert(launchcore_confirm_boot() == LAUNCHCORE_OK);
    md = latest();
    assert(launchcore_adopt_flashed_image(&md) == LAUNCHCORE_ADOPT_NONE);
}

/* Policy hook: a board may refuse (e.g. an anti-rollback floor). */
static bool refuse_adoption;
bool launchcore_adopt_image_allowed(const launchcore_metadata_t *md, launchcore_slot_id_t slot,
    const launchcore_image_header_t *header)
{
    (void)md;
    (void)slot;
    (void)header;
    return !refuse_adoption;
}

static void test_policy_hook(void)
{
    uint8_t image[IMAGE_SIZE], next[IMAGE_SIZE];
    confirmed_board(image, 60);
    make_image(next, launchcore_slot_base(LAUNCHCORE_SLOT_A), 61, SIGN_TEAM);
    flash_slot_a(next);
    refuse_adoption = true;
    launchcore_metadata_t md = latest();
    assert(launchcore_adopt_flashed_image(&md) == LAUNCHCORE_ADOPT_NONE);
    refuse_adoption = false;
    assert(launchcore_adopt_flashed_image(&md) == LAUNCHCORE_ADOPT_PENDING);
}

int main(void)
{
#if LAUNCHCORE_SIGNING
    make_key(&key_team, 0x11);
    make_key(&key_foreign, 0x22);
    memcpy(table[0].key, key_team.pk, 32);
#endif
    driver = launchcore_storage_mock_driver;
    driver.write = tear_write;
    driver.erase = failing_erase;
    launchcore_storage_set_driver(&driver);
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);

    test_factory_flash_over_stale_metadata();
    test_erase_failure_leaves_metadata0_blank();
    test_factory_flash_with_metadata_erased();
    test_swd_app_flash();
    test_bad_images_go_to_recovery();
    test_power_loss_during_adoption();
    test_unconfirmed_trial_is_bounded();
    test_no_adoption_cases();
    test_policy_hook();
    puts(LAUNCHCORE_SIGNING ? "boot_adopt (signing): ok" : "boot_adopt (no-sign): ok");
    return 0;
}
