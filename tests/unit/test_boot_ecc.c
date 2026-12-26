/*
 * A flash ECC double error in a bootloader read is damage, never a hang.
 *
 * On the STM32G4, H5, U5 and L5 a power loss while a flash word is programmed
 * can leave a word whose ECC fails; reading it raises an NMI, and the startup
 * file's NMI handler loops forever (DAQ, 2026-09-22: metadata page 1). Runs the
 * real boot flow (bootloader/src/main.c as launchcore_test_bootloader_main())
 * on the RAM mock with torn 16-byte words: the data reads as stored, ECCD is
 * set (registers from launchcore/flash_ecc_chips.h for the part this test is
 * built for, accesses modelled) and the NMI is taken at once, a few register
 * accesses later (after the read ended) or never. A weak NMI_Handler here
 * stands for the startup file's endless loop.
 *
 *   - the newest metadata page torn: the other page's record boots; the next
 *     commit rewrites the torn page
 *   - both pages torn: the default record (recovery hold), no hang
 *   - a power loss at every word of a trial-counter commit: the attempt is
 *     counted again at the next boot, never run uncounted; the trial still
 *     ends after max_boot_attempts
 *   - a pending image (mid-OTA) torn: rejected, the confirmed image boots
 *   - the confirmed image torn: rejected, the valid rollback image boots
 *   - a staged application torn: install rejected, the installed image boots
 *   - a double error in system flash during a read, one outside a read, any
 *     other NMI: reset
 *   - not ECC: a storage read error on the metadata: recovery, nothing
 *     committed (never a boot from an uninitialised record)
 */
#include "launchcore/boot.h"
#include "launchcore/flash_ecc_chips.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/recovery.h"
#include "launchcore/signing.h"
#include "launchcore/storage.h"
#include "launchcore/update.h"
#include "launchcore/update_status.h"
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "monocypher-ed25519.h"

#define HEADER_SIZE 0x200u
#define PAYLOAD_SIZE 700u
#define IMAGE_SIZE (HEADER_SIZE + PAYLOAD_SIZE)
#define WORD 16u
#define MOCK_SIZE 0x01000000u
#define ECCD 0x80000000u

int launchcore_test_bootloader_main(void);
/* bootloader/src/main.c counts zeroed reads; weak so the test also links without it. */
__attribute__((weak)) volatile uint32_t launchcore_boot_ecc_reads;
void NMI_Handler(void);

enum { RAN = 0, HANG = 1, RESET = 2, POWER = 3 };
static jmp_buf env;
static uint32_t jumped_to;
static unsigned holds;

void platform_system_reset(void) { longjmp(env, RESET); }
void platform_early_init(void) {}
void platform_clock_init(void) {}
void platform_external_ram_init(void) {}
void platform_external_flash_init(void) {}
void launchcore_jump_to_image(uint32_t vector_table_addr) { jumped_to = vector_table_addr; }
void launchcore_recovery_hold(void) { ++holds; }
/* The startup file's Default_Handler; bootloader/src/main.c may replace it. */
__attribute__((weak)) void NMI_Handler(void) { longjmp(env, HANG); }

/* ---- the flash ECC registers ---- */
static uint32_t eccr;
static int nmi_mode; /* 0 at the read, 1 four register accesses later (after the read), 2 never */
static int pending, delay, foreign_next;
static unsigned nmis;

static void take_nmi(void)
{
    pending = 0;
    ++nmis;
    NMI_Handler();
}
static void tick(void)
{
    if (pending && --delay == 0) take_nmi();
}
uint32_t test_flash_reg_read(uint32_t address)
{
    tick();
    return address == LAUNCHCORE_FLASH_ECCR ? eccr : 0u;
}
void test_flash_reg_write(uint32_t address, uint32_t value)
{
    tick();
    if (address != LAUNCHCORE_FLASH_ECCR) return;
    eccr &= ~(value & LAUNCHCORE_FLASH_ECC_FLAGS);
    if ((eccr & LAUNCHCORE_FLASH_ECC_FLAGS) == 0u) eccr = 0u; /* the address only with a flag */
}

/* ---- storage: the RAM mock with torn words ---- */
extern const launchcore_storage_driver_t launchcore_storage_mock_driver;
static uint8_t torn[MOCK_SIZE / WORD];
static long cut_word = -1; /* >=0: power lost while programming this metadata word */
static int metadata_read_error;  /* reads of a metadata page fail (a storage fault, not ECC) */
static unsigned metadata_changes; /* metadata erases and writes */
static launchcore_storage_driver_t driver;

static bool is_metadata(uint32_t addr)
{
    const launchcore_storage_layout_t *l = launchcore_storage_mock_driver.layout();
    return (addr >= l->metadata0_base && addr < l->metadata0_base + l->metadata_size) ||
           (addr >= l->metadata1_base && addr < l->metadata1_base + l->metadata_size);
}

static launchcore_storage_status_t ecc_read(uint32_t addr, void *data, uint32_t len)
{
    if (metadata_read_error && is_metadata(addr)) return LAUNCHCORE_STORAGE_ERR_READ;
    const launchcore_storage_status_t status = launchcore_storage_mock_driver.read(addr, data, len);
    if (status != LAUNCHCORE_STORAGE_OK || len == 0u) return status;
    for (uint32_t w = addr / WORD; w <= (addr + len - 1u) / WORD; ++w) {
        if (!torn[w] || (eccr & LAUNCHCORE_FLASH_ECC_FLAGS) != 0u) continue;
        eccr |= ECCD | (foreign_next ? LAUNCHCORE_FLASH_ECC_FOREIGN : 0u) | ((w * WORD) & 0xFFFFu);
        if (nmi_mode == 0) take_nmi();
        else if (nmi_mode == 1) { pending = 1; delay = 4; }
    }
    return status; /* the data reads as stored */
}

static launchcore_storage_status_t ecc_erase(uint32_t addr, uint32_t len)
{
    if (is_metadata(addr)) ++metadata_changes;
    const launchcore_storage_status_t status = launchcore_storage_mock_driver.erase(addr, len);
    if (status == LAUNCHCORE_STORAGE_OK) memset(&torn[addr / WORD], 0, len / WORD);
    return status;
}

static launchcore_storage_status_t ecc_write(uint32_t addr, const void *data, uint32_t len)
{
    if (is_metadata(addr)) ++metadata_changes;
    if (cut_word >= 0 && is_metadata(addr)) {
        const uint32_t words = (len + WORD - 1u) / WORD;
        if ((uint32_t)cut_word < words) {
            const uint32_t done = (uint32_t)cut_word * WORD;
            const uint32_t take = len - done < WORD ? len - done : WORD;
            assert(launchcore_storage_mock_driver.write(addr, data, done + take) == LAUNCHCORE_STORAGE_OK);
            torn[(addr + done) / WORD] = 1u; /* the data is there, its ECC is not */
            cut_word = -1;
            longjmp(env, POWER);
        }
    }
    return launchcore_storage_mock_driver.write(addr, data, len);
}

static void tear(uint32_t addr) { torn[addr / WORD] = 1u; }

/* ---- images (signed: the boot verifies the payload) ---- */
typedef struct {
    uint8_t sk[64];
    uint8_t pk[32];
} test_key_t;
static test_key_t key;
static launchcore_public_key_t table[1];

const launchcore_public_key_t *launchcore_signing_public_keys(size_t *count)
{
    *count = 1u;
    return table;
}

static void make_image(uint8_t image[IMAGE_SIZE], uint32_t slot_base, uint32_t minor)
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
    h.image_flags = LAUNCHCORE_IMAGE_FLAG_XIP | LAUNCHCORE_IMAGE_FLAG_SIGNED;
    h.slot_base_addr = slot_base;
    h.vector_table_addr = slot_base + HEADER_SIZE;
    h.entry_addr = reset;
    h.min_bootloader_version = 1u;
    h.signature_key_id = launchcore_public_key_id(key.pk);
    uint8_t message[LAUNCHCORE_SIGNING_IMAGE_MESSAGE_SIZE];
    launchcore_signing_image_message(&h, message);
    crypto_ed25519_sign(h.signature, key.sk, message, sizeof(message));
    h.header_crc32 = launchcore_image_header_crc(&h);
    memcpy(image, &h, sizeof(h));
}

static const uint8_t *image_hash(const uint8_t *image)
{
    return ((const launchcore_image_header_t *)image)->image_sha256;
}

static void flash(uint32_t base, const uint8_t *image)
{
    assert(driver.erase(base, 0x1000u) == LAUNCHCORE_STORAGE_OK);
    assert(driver.write(base, image, IMAGE_SIZE) == LAUNCHCORE_STORAGE_OK);
}

static const launchcore_storage_layout_t *layout(void) { return launchcore_storage_mock_driver.layout(); }
static uint32_t base(launchcore_slot_id_t slot) { return slot == LAUNCHCORE_SLOT_A ? layout()->slot_a_base : layout()->slot_b_base; }
static uint32_t entry(launchcore_slot_id_t slot) { return base(slot) + HEADER_SIZE; }

static void put_record(uint32_t page, const launchcore_metadata_t *md)
{
    launchcore_metadata_t record = *md;
    record.metadata_crc32 = launchcore_metadata_crc(&record);
    assert(driver.erase(page, layout()->metadata_size) == LAUNCHCORE_STORAGE_OK);
    assert(driver.write(page, &record, sizeof(record)) == LAUNCHCORE_STORAGE_OK);
}

/* A in slot A, confirmed (sequence `sequence`). */
static launchcore_metadata_t confirmed_a(const uint8_t *a, uint32_t sequence)
{
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    md.sequence = sequence;
    md.active_slot = LAUNCHCORE_SLOT_A;
    md.confirmed_slot = LAUNCHCORE_SLOT_A;
    md.slot_a_state = LAUNCHCORE_SLOT_CONFIRMED;
    md.max_boot_attempts = 3u;
    memcpy(md.slot_a_hash, image_hash(a), 32);
    return md;
}

static launchcore_metadata_t latest(void)
{
    launchcore_metadata_t md;
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    return md;
}

static void fresh(void)
{
    assert(driver.erase(layout()->metadata0_base, layout()->metadata_size) == 0);
    assert(driver.erase(layout()->metadata1_base, layout()->metadata_size) == 0);
    assert(driver.erase(layout()->slot_a_base, 0x1000u) == 0);
    assert(driver.erase(layout()->slot_b_base, 0x1000u) == 0);
    assert(driver.erase(layout()->app_staging_base, 0x1000u) == 0);
    eccr = 0u;
    pending = 0;
    foreign_next = 0;
}

/* One boot: RAN (jumped or held), HANG (the NMI handler looped), RESET, POWER. */
static int boot(void)
{
    jumped_to = 0u;
    holds = 0u;
    const int how = setjmp(env);
    if (how != RAN) {
        pending = 0;
        eccr = 0u;
        return how;
    }
    assert(launchcore_test_bootloader_main() == 0);
    assert(jumped_to != 0u || holds != 0u);
    return RAN;
}

static void expect_ran(int how, const char *what)
{
    if (how == RAN) return;
    printf("%s (NMI timing %d): %s\n", what, nmi_mode,
           how == HANG ? "the bootloader hangs in the NMI handler" : how == RESET ? "reset" : "power");
    fflush(stdout);
    assert(how == RAN);
}

static void test_newest_metadata_page_torn(void)
{
    uint8_t a[IMAGE_SIZE];
    fresh();
    make_image(a, base(LAUNCHCORE_SLOT_A), 1);
    flash(base(LAUNCHCORE_SLOT_A), a);
    launchcore_metadata_t md = confirmed_a(a, 1u);
    put_record(layout()->metadata0_base, &md);
    md.sequence = 2u;
    put_record(layout()->metadata1_base, &md);
    tear(layout()->metadata1_base + 16u);
    const uint32_t before = launchcore_boot_ecc_reads;
    expect_ran(boot(), "newest metadata page torn");
    assert(jumped_to == entry(LAUNCHCORE_SLOT_A));
    assert(launchcore_boot_ecc_reads > before);
    /* The torn page is the older one now: the next commit rewrites it. */
    md = latest();
    assert(md.sequence == 1u);
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
    assert(!torn[(layout()->metadata1_base + 16u) / WORD]);
    assert(latest().sequence == 2u);
}

static void test_both_metadata_pages_torn(void)
{
    uint8_t a[IMAGE_SIZE];
    fresh();
    make_image(a, base(LAUNCHCORE_SLOT_A), 2);
    flash(base(LAUNCHCORE_SLOT_A), a);
    launchcore_metadata_t md = confirmed_a(a, 1u);
    put_record(layout()->metadata0_base, &md);
    md.sequence = 2u;
    put_record(layout()->metadata1_base, &md);
    tear(layout()->metadata0_base);
    tear(layout()->metadata1_base + 32u);
    expect_ran(boot(), "both metadata pages torn");
    assert(jumped_to == 0u && holds != 0u); /* as blank metadata: wait in recovery */
}

/* A confirmed, B pending with `attempts` boots so far. */
static void trial_board(uint8_t a[IMAGE_SIZE], uint8_t b[IMAGE_SIZE], uint8_t attempts)
{
    fresh();
    make_image(a, base(LAUNCHCORE_SLOT_A), 3);
    make_image(b, base(LAUNCHCORE_SLOT_B), 4);
    flash(base(LAUNCHCORE_SLOT_A), a);
    flash(base(LAUNCHCORE_SLOT_B), b);
    launchcore_metadata_t md = confirmed_a(a, 1u);
    md.pending_slot = LAUNCHCORE_SLOT_B;
    md.slot_b_state = LAUNCHCORE_SLOT_PENDING;
    md.boot_attempts = attempts;
    memcpy(md.slot_b_hash, image_hash(b), 32);
    put_record(layout()->metadata0_base, &md);
}

static void test_trial_counter_power_cut(void)
{
    uint8_t a[IMAGE_SIZE], b[IMAGE_SIZE];
    const long words = (long)((sizeof(launchcore_metadata_t) + WORD - 1u) / WORD);
    for (long k = 0; k < words; ++k) {
        trial_board(a, b, 0u);
        cut_word = k;
        const int how = boot();
        assert(how == POWER); /* lost while counting, before the jump */
        assert(jumped_to == 0u);
        expect_ran(boot(), "trial counter commit cut");
        assert(jumped_to == entry(LAUNCHCORE_SLOT_B));
        launchcore_metadata_t md = latest();
        assert(md.pending_slot == LAUNCHCORE_SLOT_B && md.boot_attempts == 1u); /* counted once */
    }
    /* Never confirmed: the trial still ends after max_boot_attempts. */
    expect_ran(boot(), "trial boot 2");
    assert(jumped_to == entry(LAUNCHCORE_SLOT_B) && latest().boot_attempts == 2u);
    expect_ran(boot(), "trial boot 3");
    assert(jumped_to == entry(LAUNCHCORE_SLOT_B) && latest().boot_attempts == 3u);
    expect_ran(boot(), "trial over");
    assert(jumped_to == entry(LAUNCHCORE_SLOT_A));
    const launchcore_metadata_t md = latest();
    assert(launchcore_metadata_slot_state(&md, LAUNCHCORE_SLOT_B) == LAUNCHCORE_SLOT_BAD);
}

static void test_pending_image_torn(void)
{
    uint8_t a[IMAGE_SIZE], b[IMAGE_SIZE];
    trial_board(a, b, 0u);
    tear(base(LAUNCHCORE_SLOT_B) + HEADER_SIZE + 64u);
    expect_ran(boot(), "pending image torn");
    assert(jumped_to == entry(LAUNCHCORE_SLOT_A));
    launchcore_metadata_t md = latest();
    assert(launchcore_metadata_slot_state(&md, LAUNCHCORE_SLOT_B) == LAUNCHCORE_SLOT_BAD);
    assert(md.pending_slot == LAUNCHCORE_SLOT_NONE);
    expect_ran(boot(), "after the rejected trial");
    assert(jumped_to == entry(LAUNCHCORE_SLOT_A)); /* no loop */
}

static void test_confirmed_image_torn(void)
{
    uint8_t a[IMAGE_SIZE], b[IMAGE_SIZE];
    fresh();
    make_image(a, base(LAUNCHCORE_SLOT_A), 5);
    make_image(b, base(LAUNCHCORE_SLOT_B), 6);
    flash(base(LAUNCHCORE_SLOT_A), a);
    flash(base(LAUNCHCORE_SLOT_B), b);
    launchcore_metadata_t md = confirmed_a(a, 1u);
    md.slot_b_state = LAUNCHCORE_SLOT_VALID_ROLLBACK;
    memcpy(md.slot_b_hash, image_hash(b), 32);
    put_record(layout()->metadata0_base, &md);
    tear(base(LAUNCHCORE_SLOT_A) + HEADER_SIZE + 128u);
    expect_ran(boot(), "confirmed image torn");
    assert(jumped_to == entry(LAUNCHCORE_SLOT_B));
    md = latest();
    assert(launchcore_metadata_slot_state(&md, LAUNCHCORE_SLOT_A) == LAUNCHCORE_SLOT_BAD);
}

static void test_staged_application_torn(void)
{
    uint8_t a[IMAGE_SIZE], b[IMAGE_SIZE];
    fresh();
    make_image(a, base(LAUNCHCORE_SLOT_A), 7);
    make_image(b, base(LAUNCHCORE_SLOT_B), 8);
    flash(base(LAUNCHCORE_SLOT_A), a);
    flash(layout()->app_staging_base, b);
    launchcore_metadata_t md = confirmed_a(a, 1u);
    md.flags |= LAUNCHCORE_METADATA_FLAG_APP_INSTALL_PENDING;
    md.update_slot = LAUNCHCORE_SLOT_B;
    md.staged_app_size = IMAGE_SIZE;
    md.staged_app_version = launchcore_image_packed_version((const launchcore_image_header_t *)b);
    memcpy(md.staged_app_hash, image_hash(b), 32);
    put_record(layout()->metadata0_base, &md);
    tear(layout()->app_staging_base + HEADER_SIZE + 256u);
    expect_ran(boot(), "staged application torn");
    assert(jumped_to == entry(LAUNCHCORE_SLOT_A));
    md = latest();
    assert((md.flags & LAUNCHCORE_METADATA_FLAG_APP_INSTALL_PENDING) == 0u);
    assert(md.update_result == LAUNCHCORE_UPDATE_RESULT_FAILED);
    expect_ran(boot(), "after the rejected install");
    assert(jumped_to == entry(LAUNCHCORE_SLOT_A));
}

/* Not ECC: the storage driver reports a read error on the metadata. The
 * records may be intact, so nothing is committed over them and the board
 * waits in recovery (as for a failed storage init), never booting from an
 * uninitialised record. Stack garbage that could look like a record is
 * planted first. */
static __attribute__((noinline)) void plant_stack_garbage(void)
{
    volatile uint8_t garbage[4096];
    for (size_t i = 0; i < sizeof(garbage); ++i) garbage[i] = (uint8_t)(i & 1u ? 0x00u : 0x01u);
}

static void test_metadata_read_error(void)
{
    uint8_t a[IMAGE_SIZE];
    fresh();
    make_image(a, base(LAUNCHCORE_SLOT_A), 10);
    flash(base(LAUNCHCORE_SLOT_A), a);
    launchcore_metadata_t md = confirmed_a(a, 1u);
    put_record(layout()->metadata0_base, &md);
    metadata_changes = 0u;
    metadata_read_error = 1;
    plant_stack_garbage();
    const int how = boot();
    metadata_read_error = 0;
    expect_ran(how, "metadata read error");
    if (jumped_to != 0u || metadata_changes != 0u) {
        printf("metadata read error: %s%s\n", jumped_to != 0u ? "booted an image" : "held",
               metadata_changes != 0u ? ", committed over the metadata" : "");
        fflush(stdout);
    }
    assert(jumped_to == 0u && holds != 0u);
    assert(metadata_changes == 0u);
    assert(latest().sequence == 1u);
}

static void test_other_nmis_reset(void)
{
    /* No ECC error: some other NMI. */
    pending = 0;
    eccr = 0u;
    int how = setjmp(env);
    if (how == RAN) { NMI_Handler(); assert(0); }
    assert(how == RESET);
    /* A double error outside a guarded read. */
    eccr = ECCD | 0x40u;
    how = setjmp(env);
    if (how == RAN) { NMI_Handler(); assert(0); }
    assert(how == RESET);
    eccr = 0u;
    /* A double error in system flash during a read (at once only: a late or
     * missing NMI of it is not this test's case). */
    if (nmi_mode == 0) {
        uint8_t a[IMAGE_SIZE];
        fresh();
        make_image(a, base(LAUNCHCORE_SLOT_A), 9);
        flash(base(LAUNCHCORE_SLOT_A), a);
        launchcore_metadata_t md = confirmed_a(a, 1u);
        put_record(layout()->metadata0_base, &md);
        tear(base(LAUNCHCORE_SLOT_A) + HEADER_SIZE + 32u);
        foreign_next = 1;
        how = boot();
        foreign_next = 0;
        assert(how == RESET);
    }
}

int main(void)
{
    uint8_t seed[32]; /* TEST ONLY */
    memset(seed, 0x11, sizeof(seed));
    crypto_ed25519_key_pair(key.sk, key.pk, seed);
    memcpy(table[0].key, key.pk, 32);
    driver = launchcore_storage_mock_driver;
    driver.read = ecc_read;
    driver.write = ecc_write;
    driver.erase = ecc_erase;
    launchcore_storage_set_driver(&driver);
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
    for (nmi_mode = 0; nmi_mode < 3; ++nmi_mode) {
        test_newest_metadata_page_torn();
        test_both_metadata_pages_torn();
        test_trial_counter_power_cut();
        test_pending_image_torn();
        test_confirmed_image_torn();
        test_staged_application_torn();
        test_metadata_read_error();
        test_other_nmis_reset();
    }
    printf("boot_ecc (%s): ok, %u NMIs, %u reads zeroed\n", LAUNCHCORE_TEST_CHIP, nmis,
           (unsigned)launchcore_boot_ecc_reads);
    return 0;
}
