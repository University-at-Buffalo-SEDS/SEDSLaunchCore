/*
 * Two bootloader copies: the real first stage, bundle update, staged-bundle
 * processing and boot confirmation on a simulated board, over resets, hangs and
 * power losses. Built once per chip family (FIRST_STAGE_CHIP_*): the watchdog
 * addresses, the flash word size, and how a word torn by a power loss reads:
 *  - STM32H7: a bus fault the first stage ignores; the read gives other data.
 *  - ECC chips (G4, H5, U5, L5): an NMI, and the read gives the stored data,
 *    which is the hard case: only the NMI tells.
 */
#include "launchcore/boot_info.h"
#include "launchcore/bootloader_copies.h"
#include "launchcore/bundle.h"
#include "launchcore/first_stage.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/platform.h"
#include "launchcore/update.h"
#include "launchcore/update_status.h"
#include "launchcore/read_guard.h"
#include "first_stage_chips.h"
#include <assert.h>
#include <setjmp.h>
#include <stddef.h>
#include <string.h>

uint32_t test_bootloader_version;
launchcore_first_stage_handoff_t test_handoff;
_Alignas(8) uint8_t __launchcore_boot_info_start[LAUNCHCORE_BOOT_INFO_REGION_SIZE];

#define COPY_SIZE 0x2000u
#define COPY_A 0x20000u
#define COPY_B 0x22000u
#define RAM 0x24000000u
#define BOOT_SIZE 1010u /* not whole words */

#if defined(FIRST_STAGE_CHIP_STM32G4) || defined(FIRST_STAGE_CHIP_STM32L5)
#define WORD 8u /* flash programming unit */
#elif defined(FIRST_STAGE_CHIP_STM32H7)
#define WORD 32u
#else
#define WORD 16u
#endif
#define TORN_NOTE (FIRST_STAGE_STACK - 4u)

static uint8_t flash[0x24000], ram[COPY_SIZE];
static bool torn[sizeof(flash) / WORD]; /* flash words that fail their ECC */
static uint32_t torn_note, eccr_cleared;
void first_stage_nmi(void);

/* The flash ECC flags. A left-over ECCC (a corrected single error) stops the
 * next double error from setting ECCD and raising the NMI until it is cleared
 * (RM0456 7.3.2): the worst case is modelled. */
static uint32_t eccr;
static bool eccc_left;
#ifdef FS_FLASH_ACR
/* G4 FLASH_ACR, as after reset: data cache on. Worst case: with it on, a torn
 * word answers from a line filled earlier, without an NMI. */
static uint32_t acr = 0x00040601u;
#endif
#define ECCC_BIT 0x40000000u

#if FS_TORN_NMI
void test_flash_reg_write(uint32_t a, uint32_t v)
{
    if (a == FS_ECCR) {
        assert(v == FS_ECC_FLAGS);
        ++eccr_cleared;
        eccr &= ~v;
#ifndef FS_ECCC_AT
        if ((v & ECCC_BIT) != 0u) eccc_left = false;
#endif
    }
#ifdef FS_ECCC_AT
    else if (a == FS_ECCC_AT) {
        assert(v == FS_ECCC_FLAG);
        eccc_left = false;
    }
#endif
    else assert(0);
}
uint32_t test_flash_reg_read(uint32_t a)
{
    assert(a == FS_ECCR);
    return eccr;
}

/* A read of a torn word: ECCD and the NMI, unless a left-over ECCC hides it. */
static bool torn_read(void)
{
    if (eccc_left) return false;
    eccr |= 0x80000000u;
    return true;
}
#endif
#if FS_TORN_NMI
static int nmi_defer, nmi_countdown;
void first_stage_nmi(void);
static void torn_nmi(void)
{
    if (nmi_defer == 0) first_stage_nmi();
    else if (nmi_countdown == 0) nmi_countdown = nmi_defer + 1; /* the wrapper counts this read too */
}
#endif
static bool watchdog;
static uint32_t jumped;
static jmp_buf reset_jump;
static int power_after = -1; /* flash writes until the power fails */

/* ------------------------------------------------ the chip, as the first stage sees it */

/* A real NMI is taken some instructions after the read that raised it
 * (nmi_defer, see torn_nmi()): 0 = at once, in the read; k > 0 = right after
 * the k-th first_stage_get() that follows the torn read, so every gap between
 * two reads is tried. */
static uint32_t first_stage_get_raw(uint32_t a);
uint32_t first_stage_get(uint32_t a)
{
    const uint32_t v = first_stage_get_raw(a);
#if FS_TORN_NMI
    if (nmi_countdown > 0 && --nmi_countdown == 0) first_stage_nmi();
#endif
    return v;
}
static uint32_t first_stage_get_raw(uint32_t a)
{
    uint32_t v;
    assert(a % 4u == 0u);
    if (a == TORN_NOTE) return torn_note;
#if FS_TORN_NMI
    if (a == FS_ECCR) return eccr;
#endif
#ifdef FS_FLASH_ACR
    if (a == FS_FLASH_ACR) return acr;
#endif
    if (a >= 0xF0000000u) {
        assert(a - 0xF0000000u < sizeof(test_handoff));
        return ((const uint32_t *)&test_handoff)[(a - 0xF0000000u) / 4u];
    }
    if (a >= RAM) {
        assert(a - RAM <= sizeof(ram) - 4u);
        memcpy(&v, ram + (a - RAM), 4u);
        return v;
    }
    assert(a <= sizeof(flash) - 4u);
    memcpy(&v, flash + a, 4u);
#if FS_TORN_NMI
#ifdef FS_FLASH_ACR
    if (torn[a / WORD] && (acr & FS_FLASH_ACR_DCEN) == 0u && torn_read()) torn_nmi();
#else
    if (torn[a / WORD] && torn_read()) torn_nmi(); /* and the stored data */
#endif
#else
    if (torn[a / WORD]) return 0xDEADDEADu; /* ignored bus fault */
#endif
    return v;
}
void first_stage_put(uint32_t a, uint32_t v)
{
    if (a == TORN_NOTE) torn_note = v;
#ifdef FS_FLASH_ACR
    else if (a == FS_FLASH_ACR) {
        if ((v & FS_FLASH_ACR_DCRST) != 0u) assert((acr & FS_FLASH_ACR_DCEN) == 0u); /* only with DCEN off */
        acr = v;
    }
#endif
    else if (a >= 0xF0000000u) {
        assert(a - 0xF0000000u < sizeof(test_handoff));
        ((uint32_t *)&test_handoff)[(a - 0xF0000000u) / 4u] = v;
    }
    else if (a == FS_IWDG_KR || a == FS_IWDG_PR) watchdog = true;
#if FS_TORN_NMI
    else if (a == FS_ECCR) test_flash_reg_write(a, v);
#ifdef FS_ECCC_AT
    else if (a == FS_ECCC_AT) test_flash_reg_write(a, v);
#endif
#endif
    else {
        assert(a >= RAM && a - RAM <= sizeof(ram) - 4u); /* never flash */
        memcpy(ram + (a - RAM), &v, 4u);
    }
}
void first_stage_jump(uint32_t vectors) { jumped = vectors; }
void first_stage(void);

/* ------------------------------------------------ the storage driver */

static launchcore_storage_status_t init(void) { return LAUNCHCORE_STORAGE_OK; }
static void power(void)
{
    if (power_after > 0 && --power_after == 0) {
        power_after = -1;
        memset(&test_handoff, 0x5A, sizeof(test_handoff));
        longjmp(reset_jump, 2);
    }
}
static launchcore_storage_status_t erase(uint32_t a, uint32_t n)
{
    assert(a + n <= sizeof(flash));
    memset(flash + a, 0xFF, n);
    memset(torn + a / WORD, 0, n / WORD);
    power();
    return LAUNCHCORE_STORAGE_OK;
}
static launchcore_storage_status_t write(uint32_t a, const void *d, uint32_t n)
{
    assert(a + n <= sizeof(flash));
    if (a >= COPY_A) {
        assert(a % 32u == 0u);
        for (uint32_t i = 0u; i < n; ++i)
            if (flash[a + i] != 0xFFu || torn[(a + i) / WORD]) return LAUNCHCORE_STORAGE_ERR_WRITE;
        /* Dies in the middle of this word: on the ECC chips the data is all
         * there and only the ECC is torn. */
        if (power_after == 1) { /* any word of the write, in turn */
            static uint32_t turn;
            torn[a / WORD + turn++ % (n / WORD)] = true;
        }
    }
    memcpy(flash + a, d, n);
    power();
    return LAUNCHCORE_STORAGE_OK;
}
static launchcore_storage_status_t read(uint32_t a, void *d, uint32_t n)
{
    if (a > sizeof(flash) || n > sizeof(flash) - a) return LAUNCHCORE_STORAGE_ERR_RANGE;
    memcpy(d, flash + a, n);
    for (uint32_t i = 0u; i < n; i += 1u) {
        if (!torn[(a + i) / WORD]) continue;
#if FS_TORN_NMI
        if (torn_read()) launchcore_flash_ecc_nmi(); /* the board's NMI_Handler; the data reads as stored */
        break;
#else
        ((uint8_t *)d)[i] = 0xA5u;
#endif
    }
    return LAUNCHCORE_STORAGE_OK;
}
static launchcore_storage_status_t mapped(void) { return LAUNCHCORE_STORAGE_OK; }
static bool executable(uint32_t a) { (void)a; return true; }
static launchcore_storage_layout_t layout = {
    .slot_a_base = 0x10000u, .slot_a_size = 0x8000u, .slot_b_base = 0x18000u, .slot_b_size = 0x8000u,
    .metadata0_base = 0x1000u, .metadata1_base = 0x2000u, .metadata_size = 0x1000u,
    .persistent_data_base = 0x4000u, .persistent_data_size = 0x4000u, .supports_xip = true,
};
static const launchcore_storage_layout_t *get_layout(void) { return &layout; }
static const launchcore_storage_driver_t driver = {
    .init = init, .erase = erase, .write = write, .read = read,
    .enable_memory_mapped = mapped, .is_executable_addr = executable, .layout = get_layout,
};

uint32_t platform_get_reset_reason(void) { return 0u; }
void platform_system_reset(void) { longjmp(reset_jump, 1); }
bool platform_flash_bootloader_image(uint32_t source, uint32_t size)
{
    if (!launchcore_bootloader_copy_request_trial(source, size)) return false;
    platform_system_reset();
    return true;
}

/* ------------------------------------------------ the board */

static uint8_t bundle[256u + BOOT_SIZE];

static void make_bundle(uint32_t version)
{
    launchcore_bundle_header_t h;
    uint8_t *image = bundle + 256u;
    const uint32_t vectors[2] = {RAM + 0x10000u, RAM + 0x201u};
    memset(bundle, 0, sizeof(bundle));
    for (uint32_t i = 0u; i < BOOT_SIZE; ++i) image[i] = (uint8_t)(i * 7u + version);
    memcpy(image, vectors, sizeof(vectors));
    memcpy(image + 8u, &version, 4u);
    memset(&h, 0, sizeof(h));
    h.magic = LAUNCHCORE_BUNDLE_MAGIC;
    h.version = LAUNCHCORE_BUNDLE_VERSION;
    h.header_size = sizeof(h);
    h.total_size = sizeof(bundle);
    h.bootloader_offset = 256u;
    h.bootloader_size = BOOT_SIZE;
    h.bootloader_version = version;
    h.bootloader_crc32 = launchcore_crc32(image, BOOT_SIZE);
    launchcore_sha256(image, BOOT_SIZE, h.bootloader_sha256);
    h.header_crc32 = launchcore_bundle_header_crc(&h);
    memcpy(bundle, &h, sizeof(h));
}

static void fill_mark(uint32_t base, uint32_t at, uint32_t word)
{
    for (uint32_t i = 0u; i < 32u; i += 4u) memcpy(flash + base + at + i, &word, 4u);
}

/* As tools/mkbootfactory.py writes them: both copies, confirmed. */
static void factory(uint32_t version)
{
    memset(flash, 0xFF, sizeof(flash));
    memset(torn, 0, sizeof(torn));
    eccr = 0u;
    eccc_left = false;
    make_bundle(version);
    for (uint32_t base = COPY_A; base <= COPY_B; base += COPY_SIZE) {
        memcpy(flash + base, bundle, sizeof(bundle));
        fill_mark(base, LAUNCHCORE_COPY_CONFIRMED_AT(COPY_SIZE), LAUNCHCORE_COPY_CONFIRMED);
    }
    memset(&test_handoff, 0xC3, sizeof(test_handoff)); /* RAM after power-on */
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    md.active_slot = md.confirmed_slot = LAUNCHCORE_SLOT_A;
    md.slot_a_state = LAUNCHCORE_SLOT_CONFIRMED;
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
}

static launchcore_metadata_t metadata(void)
{
    launchcore_metadata_t md;
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    return md;
}



/* One power-up or reset up to the application. hangs: this version never gets
 * there. Returns the bootloader version that started the application, 0 if the
 * board hung (the caller resets), and counts the resets in between. */
static unsigned resets;
static uint32_t boot(uint32_t hangs)
{
    resets = 0u;
    (void)setjmp(reset_jump);
    assert(++resets < 6u);
    watchdog = false;
    jumped = 0u;
    first_stage();
#ifdef FS_FLASH_ACR
    assert((acr & FS_FLASH_ACR_DCEN) != 0u && (acr & FS_FLASH_ACR_DCRST) == 0u); /* as a reset leaves it */
#endif
    if (jumped != RAM) return 0u;
    memcpy(&test_bootloader_version, ram + 8u, 4u);
    const launchcore_bootloader_copies_t now = launchcore_bootloader_copies_started();
    assert(now.running >= 0 && now.trial == watchdog);
    if (test_bootloader_version == hangs) return 0u;
    launchcore_bootloader_copies_layout(&layout, COPY_A, COPY_B, COPY_SIZE, now.running);
    launchcore_metadata_t md = metadata();
    assert(launchcore_process_staged_bundle(&md)); /* never ends in recovery */
    launchcore_image_header_t header;
    memset(&header, 0, sizeof(header));
    launchcore_boot_info_publish(&md, LAUNCHCORE_SLOT_A, false, &header);
    return test_bootloader_version;
}

static void app_start(void)
{
    const launchcore_bootloader_copies_t now = launchcore_bootloader_copies_from_boot_info();
    launchcore_bootloader_copies_layout(&layout, COPY_A, COPY_B, COPY_SIZE, now.running);
}

static launchcore_status_t app_updates(uint32_t version)
{
    app_start();
    make_bundle(version);
    launchcore_status_t st = launchcore_bundle_update_begin(sizeof(bundle));
    for (uint32_t at = 0u; st == LAUNCHCORE_OK && at < sizeof(bundle); at += 160u)
        st = launchcore_bundle_update_write(bundle + at, sizeof(bundle) - at < 160u ? sizeof(bundle) - at : 160u);
    if (st == LAUNCHCORE_OK) st = launchcore_bundle_update_finish();
    if (st != LAUNCHCORE_OK) (void)launchcore_bundle_update_abort();
    return st;
}

static void app_confirms(void)
{
    app_start();
    assert(launchcore_confirm_boot() == LAUNCHCORE_OK);
}

static void expect_result(uint8_t result, uint8_t reason)
{
    const launchcore_metadata_t md = metadata();
    assert(md.update_kind == LAUNCHCORE_UPDATE_KIND_BOOTLOADER);
    assert(md.update_result == result && md.update_reason == reason);
    assert((md.flags & LAUNCHCORE_METADATA_FLAG_BOOTLOADER_UPDATE_PENDING) == 0u);
}

/* ------------------------------------------------ tests */

static void test_good_updates(void)
{
    factory(5u);
    assert(boot(0u) == 5u && resets == 1u);
    for (uint32_t version = 6u; version < 10u; ++version) { /* A to B and back */
        app_confirms();
        assert(app_updates(version) == LAUNCHCORE_OK);
        assert(boot(0u) == version && resets == 2u && watchdog);
        expect_result(LAUNCHCORE_UPDATE_RESULT_VALIDATED, LAUNCHCORE_UPDATE_REASON_NONE);
        app_confirms();
        expect_result(LAUNCHCORE_UPDATE_RESULT_SUCCESS, LAUNCHCORE_UPDATE_REASON_NONE);
        assert(boot(0u) == version && resets == 1u && !watchdog);
        assert(launchcore_bootloader_copies_started().running == (int)(version & 1u ? 0 : 1));
    }
}

static void test_bad_bootloader_is_left(void)
{
    factory(5u);
    assert(boot(0u) == 5u);
    assert(app_updates(6u) == LAUNCHCORE_OK);
    assert(boot(6u) == 0u && watchdog); /* hangs, with the watchdog running */
    assert(boot(6u) == 5u && resets == 1u);
    expect_result(LAUNCHCORE_UPDATE_RESULT_FAILED, LAUNCHCORE_UPDATE_REASON_NOT_CONFIRMED);
    assert(boot(6u) == 5u && resets == 1u); /* and is not tried again */
    /* The next one works. */
    assert(app_updates(7u) == LAUNCHCORE_OK);
    assert(boot(6u) == 7u);
    app_confirms();
    assert(boot(6u) == 7u && resets == 1u);
}

static void test_unconfirmed_bootloader_is_left(void)
{
    factory(5u);
    assert(boot(0u) == 5u);
    assert(app_updates(6u) == LAUNCHCORE_OK);
    assert(boot(0u) == 6u); /* starts the application */
    assert(app_updates(7u) == LAUNCHCORE_ERR_BAD_STATE); /* would erase the way back */
    /* ... which crashes before it confirms */
    assert(boot(0u) == 5u && resets == 1u);
    expect_result(LAUNCHCORE_UPDATE_RESULT_FAILED, LAUNCHCORE_UPDATE_REASON_NOT_CONFIRMED);
}

/* The power fails at any flash operation of the update, the trial start or the
 * confirmation. The board must always start again, and take the update after. */
static void test_power_loss_anywhere(void)
{
    unsigned losses = 0u;
    for (int at = 1; at < 200; ++at) {
        factory(5u);
        assert(boot(0u) == 5u);
        power_after = at;
        if (setjmp(reset_jump) == 0) {
            assert(app_updates(6u) == LAUNCHCORE_OK);
            uint32_t version = boot(0u); /* a loss inside goes on as its reset */
            assert(version == 5u || version == 6u);
            if (power_after > 0 && setjmp(reset_jump) == 0) app_confirms();
        }
        const bool lost = power_after < 0;
        power_after = -1;
        launchcore_bundle_update_abort();
        uint32_t version = boot(0u);
        if (version == 6u) app_confirms();
        version = boot(0u);
        assert(version == 5u || version == 6u);
        app_confirms();
        assert(app_updates(8u) == LAUNCHCORE_OK);
        assert(boot(0u) == 8u);
        app_confirms();
        assert(boot(0u) == 8u && resets == 1u);
        if (!lost) break;
        ++losses;
    }
    assert(losses > 10u && losses < 199u);
}

static void test_damaged_copies(void)
{
    factory(5u);
    assert(boot(0u) == 5u);
    assert(app_updates(6u) == LAUNCHCORE_OK);
    assert(boot(0u) == 6u);
    app_confirms();
    flash[COPY_B + 700u] ^= 1u; /* one bit of the newer one */
    assert(boot(0u) == 5u);
    flash[COPY_B + 700u] ^= 1u;
    torn[(COPY_B + 700u) / WORD] = true;
    assert(boot(0u) == 5u);
    flash[COPY_A + 700u] ^= 1u; /* nothing left: the chip's own loader */
    assert(boot(0u) == 0u && jumped == FS_SYSTEM_LOADER);
    factory(5u);
    fill_mark(COPY_A, LAUNCHCORE_COPY_CONFIRMED_AT(COPY_SIZE), 0u); /* unconfirmed is better than nothing */
    flash[COPY_B + 700u] ^= 1u;
    assert(boot(0u) == 5u);
}

/* Power lost while the application confirms: the CONFIRMED mark of the new
 * copy is torn. On the ECC chips it even reads as set; it must not count. */
static void test_torn_confirmation(void)
{
    factory(5u);
    assert(boot(0u) == 5u);
    assert(app_updates(6u) == LAUNCHCORE_OK);
    assert(boot(0u) == 6u);
    app_confirms();
    torn[(COPY_B + LAUNCHCORE_COPY_CONFIRMED_AT(COPY_SIZE)) / WORD] = true;
    eccr_cleared = 0u;
    assert(boot(0u) == 5u && resets == 1u); /* back to the copy that is surely confirmed */
#if FS_TORN_NMI
    assert(eccr_cleared > 0u); /* the first stage ended the NMI */
#endif
    /* and the board still takes the next update */
    app_confirms();
    assert(app_updates(7u) == LAUNCHCORE_OK);
    assert(boot(0u) == 7u);
    app_confirms();
    assert(boot(0u) == 7u && resets == 1u);
}

#if FS_TORN_NMI
/* The NMI comes late, in every gap between the reads that follow the torn one:
 * the torn confirmation must still be seen (ECCD read before the note). */
static void test_late_nmi(void)
{
    for (int k = 1; k <= 8; ++k) {
        nmi_defer = k;
        nmi_countdown = 0;
        test_torn_confirmation();
    }
    nmi_defer = 0;
    nmi_countdown = 0;
}

/* A corrected single error earlier left ECCC set: without clearing it first, a
 * torn mark would read as set with no NMI at all. */
static void test_left_over_single_error(void)
{
    factory(5u);
    assert(boot(0u) == 5u);
    assert(app_updates(6u) == LAUNCHCORE_OK);
    assert(boot(0u) == 6u);
    app_confirms();
    torn[(COPY_B + LAUNCHCORE_COPY_CONFIRMED_AT(COPY_SIZE)) / WORD] = true;
    /* the application (read guard): the running copy is not surely confirmed */
    eccc_left = true;
    app_start();
    assert(!launchcore_bootloader_may_update());
    /* the first stage */
    eccc_left = true;
    assert(boot(0u) == 5u && resets == 1u);
}
#endif

static void test_refusals(void)
{
    factory(5u);
    assert(boot(0u) == 5u);
    /* An image for the old single bootloader (runs from flash). */
    app_start();
    make_bundle(6u);
    const uint32_t vectors[2] = {RAM + 0x10000u, 0x08000201u};
    launchcore_bundle_header_t h;
    memcpy(&h, bundle, sizeof(h));
    memcpy(bundle + 256u, vectors, sizeof(vectors));
    h.bootloader_crc32 = launchcore_crc32(bundle + 256u, BOOT_SIZE);
    launchcore_sha256(bundle + 256u, BOOT_SIZE, h.bootloader_sha256);
    h.header_crc32 = launchcore_bundle_header_crc(&h);
    memcpy(bundle, &h, sizeof(h));
    assert(launchcore_bundle_update_begin(sizeof(bundle)) == LAUNCHCORE_OK);
    assert(launchcore_bundle_update_write(bundle, sizeof(bundle)) == LAUNCHCORE_OK);
    assert(launchcore_bundle_update_finish() == LAUNCHCORE_OK);
    assert(boot(0u) == 5u);
    expect_result(LAUNCHCORE_UPDATE_RESULT_FAILED, LAUNCHCORE_UPDATE_REASON_FLASH);
    assert(boot(0u) == 5u);
    /* A board without a first stage: refused before anything is erased. */
    launchcore_boot_info_t info;
    launchcore_boot_info_init(&info);
    assert(launchcore_boot_info_write(__launchcore_boot_info_start, sizeof(__launchcore_boot_info_start), &info));
    uint8_t before[2u * COPY_SIZE];
    memcpy(before, flash + COPY_A, sizeof(before));
    assert(app_updates(7u) == LAUNCHCORE_ERR_NO_SPACE);
    assert(memcmp(before, flash + COPY_A, sizeof(before)) == 0);
    app_confirms(); /* writes no mark either */
    assert(memcmp(before, flash + COPY_A, sizeof(before)) == 0);
}

int main(void)
{
    launchcore_storage_set_driver(&driver);
    test_good_updates();
    test_bad_bootloader_is_left();
    test_unconfirmed_bootloader_is_left();
    test_power_loss_anywhere();
    test_damaged_copies();
    test_torn_confirmation();
#if FS_TORN_NMI
    test_left_over_single_error();
    test_late_nmi();
#endif
    test_refusals();
    return 0;
}
