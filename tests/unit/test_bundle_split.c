/*
 * Bundles on an A/B layout without an application staging area (external-flash
 * H7 boards): the application goes to the inactive slot while it arrives, the
 * bootloader to its own staging area, and one metadata commit arms both.
 */
#include "launchcore/boot_info.h"
#include "launchcore/bundle.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/platform.h"
#include "launchcore/storage.h"
#include "launchcore/update.h"
#include <assert.h>
#include <string.h>

#define A LAUNCHCORE_SLOT_A
#define B LAUNCHCORE_SLOT_B
#define NONE LAUNCHCORE_SLOT_NONE
#define SLOT_SIZE 0x8000u
#define SLOT_A_BASE 0x10000u
#define SLOT_B_BASE 0x18000u
#define STAGING_BASE 0x20000u
#define STAGING_SIZE 0x1000u
#define WRITE_UNIT 32u
#define BOOT_SIZE 1009u /* not a multiple of the write unit */
#define PAYLOAD_SIZE 5003u
#define RUNNING LAUNCHCORE_BOOTLOADER_VERSION

_Alignas(8) uint8_t __launchcore_boot_info_start[LAUNCHCORE_BOOT_INFO_REGION_SIZE];

static uint8_t flash[0x30000];
static unsigned erases_a, erases_b, commits_fail, boot_flashes;
static uint8_t boot_image[BOOT_SIZE];

uint32_t platform_get_reset_reason(void) { return 0u; }
void platform_system_reset(void) {}
bool platform_flash_bootloader_image(uint32_t source, uint32_t size)
{
    assert(source >= STAGING_BASE && source + size <= STAGING_BASE + STAGING_SIZE);
    assert(size == BOOT_SIZE && memcmp(flash + source, boot_image, size) == 0);
    ++boot_flashes;
    return true;
}

static launchcore_storage_status_t init(void) { return LAUNCHCORE_STORAGE_OK; }
static launchcore_storage_status_t erase(uint32_t a, uint32_t n)
{
    if (a > sizeof(flash) || n > sizeof(flash) - a) return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (a == SLOT_A_BASE) ++erases_a;
    if (a == SLOT_B_BASE) ++erases_b;
    memset(flash + a, 0xFF, n);
    return LAUNCHCORE_STORAGE_OK;
}
static launchcore_storage_status_t write(uint32_t a, const void *d, uint32_t n)
{
    if (a > sizeof(flash) || n > sizeof(flash) - a) return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (a >= SLOT_A_BASE) { /* slots and staging: aligned, erased, never twice */
        assert(a % WRITE_UNIT == 0u);
        for (uint32_t i = 0u; i < n; ++i) assert(flash[a + i] == 0xFFu);
    } else if (commits_fail != 0u) {
        return LAUNCHCORE_STORAGE_ERR_WRITE;
    }
    memcpy(flash + a, d, n);
    return LAUNCHCORE_STORAGE_OK;
}
static launchcore_storage_status_t read(uint32_t a, void *d, uint32_t n)
{
    if (a > sizeof(flash) || n > sizeof(flash) - a) return LAUNCHCORE_STORAGE_ERR_RANGE;
    memcpy(d, flash + a, n);
    return LAUNCHCORE_STORAGE_OK;
}
static launchcore_storage_status_t mapped(void) { return LAUNCHCORE_STORAGE_OK; }
static bool executable(uint32_t a) { return a >= SLOT_A_BASE && a < STAGING_BASE; }
static const launchcore_storage_layout_t layout = {
    .slot_a_base = SLOT_A_BASE, .slot_a_size = SLOT_SIZE,
    .slot_b_base = SLOT_B_BASE, .slot_b_size = SLOT_SIZE,
    .metadata0_base = 0x1000u, .metadata1_base = 0x2000u, .metadata_size = 0x1000u,
    .bootloader_staging_base = STAGING_BASE, .bootloader_staging_size = STAGING_SIZE,
    .persistent_data_base = 0x4000u, .persistent_data_size = 0x4000u,
    .supports_xip = true,
};
static const launchcore_storage_layout_t *get_layout(void) { return &layout; }
static const launchcore_storage_driver_t driver = {
    .init = init, .erase = erase, .write = write, .read = read,
    .enable_memory_mapped = mapped, .is_executable_addr = executable, .layout = get_layout,
};

static uint8_t app[sizeof(launchcore_image_header_t) + PAYLOAD_SIZE];
static uint8_t bytes[16384];

static void make_app(uint32_t base)
{
    launchcore_image_header_t h;
    uint8_t *payload = app + sizeof(h);
    for (size_t i = 0; i < PAYLOAD_SIZE; ++i) payload[i] = (uint8_t)(i * 13u + 7u);
    memset(&h, 0, sizeof(h));
    h.magic = LAUNCHCORE_IMAGE_MAGIC;
    h.header_version = LAUNCHCORE_IMAGE_HEADER_VERSION;
    h.header_size = sizeof(h);
    h.image_size = PAYLOAD_SIZE;
    h.image_crc32 = launchcore_crc32(payload, PAYLOAD_SIZE);
    launchcore_sha256(payload, PAYLOAD_SIZE, h.image_sha256);
    h.version_major = 5u;
    h.image_flags = LAUNCHCORE_IMAGE_FLAG_APPLICATION | LAUNCHCORE_IMAGE_FLAG_XIP;
    h.slot_base_addr = base;
    h.vector_table_addr = base + sizeof(h);
    h.entry_addr = base + sizeof(h) + 1u;
    h.header_crc32 = launchcore_image_header_crc(&h);
    memcpy(app, &h, sizeof(h));
}

static uint32_t make_bundle(bool with_boot, uint32_t boot_version, bool with_app)
{
    launchcore_bundle_header_t h;
    memset(bytes, 0, sizeof(bytes));
    memset(&h, 0, sizeof(h));
    h.magic = LAUNCHCORE_BUNDLE_MAGIC;
    h.version = LAUNCHCORE_BUNDLE_VERSION;
    h.header_size = sizeof(h);
    uint32_t end = 256u;
    if (with_boot) {
        for (size_t i = 0; i < BOOT_SIZE; ++i) boot_image[i] = (uint8_t)(i * 7u + 1u);
        h.bootloader_offset = end;
        h.bootloader_size = BOOT_SIZE;
        h.bootloader_version = boot_version;
        h.bootloader_crc32 = launchcore_crc32(boot_image, BOOT_SIZE);
        launchcore_sha256(boot_image, BOOT_SIZE, h.bootloader_sha256);
        memcpy(bytes + end, boot_image, BOOT_SIZE);
        h.total_size = end + BOOT_SIZE;
        end = (h.total_size + 255u) & ~255u;
    }
    if (with_app) {
        h.app_offset = end;
        h.app_size = sizeof(app);
        memcpy(h.app_sha256, app + offsetof(launchcore_image_header_t, image_sha256), 32u);
        memcpy(bytes + end, app, sizeof(app));
        h.total_size = end + sizeof(app);
    }
    h.header_crc32 = launchcore_bundle_header_crc(&h);
    memcpy(bytes, &h, sizeof(h));
    return h.total_size;
}

static launchcore_status_t send(uint32_t size, uint32_t chunk)
{
    launchcore_status_t st = launchcore_bundle_update_begin(size);
    for (uint32_t at = 0u; st == LAUNCHCORE_OK && at < size; at += chunk)
        st = launchcore_bundle_update_write(bytes + at, size - at < chunk ? size - at : chunk);
    if (st == LAUNCHCORE_OK) st = launchcore_bundle_update_finish();
    if (st != LAUNCHCORE_OK) (void)launchcore_bundle_update_abort();
    return st;
}

/* A confirmed application in slot A on a board with this bootloader. */
static void board(uint32_t bootloader_version)
{
    memset(flash, 0xFF, sizeof(flash));
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    md.active_slot = A;
    md.confirmed_slot = A;
    md.slot_a_state = LAUNCHCORE_SLOT_CONFIRMED;
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
    launchcore_boot_info_t info;
    launchcore_boot_info_init(&info);
    info.bootloader_version = bootloader_version;
    assert(launchcore_boot_info_write(__launchcore_boot_info_start, sizeof(__launchcore_boot_info_start), &info));
    erases_a = erases_b = boot_flashes = 0u;
}

static launchcore_metadata_t metadata(void)
{
    launchcore_metadata_t md;
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    return md;
}

static void expect_app_pending(void)
{
    launchcore_metadata_t md = metadata();
    assert(md.pending_slot == B && md.confirmed_slot == A);
    assert(launchcore_metadata_slot_state(&md, B) == LAUNCHCORE_SLOT_PENDING);
    assert(memcmp(flash + SLOT_B_BASE, app, sizeof(app)) == 0);
    assert(erases_a == 0u);
}

/* What the bootloader does over two resets. */
static void boot_applies_bootloader(void)
{
    launchcore_metadata_t md = metadata();
    assert(!launchcore_process_staged_bundle(&md)); /* rewrites itself, resets */
    assert(boot_flashes == 1u);
    md = metadata();
    assert(launchcore_process_staged_bundle(&md));
    md = metadata();
    assert((md.flags & (LAUNCHCORE_METADATA_FLAG_BOOTLOADER_UPDATE_PENDING |
        LAUNCHCORE_METADATA_FLAG_BOOTLOADER_UPDATE_CONTINUE_APP)) == 0u);
    assert(boot_flashes == 1u);
}

static void test_combined(void)
{
    static const uint32_t chunks[] = {32u, 160u, 448u, 4096u, sizeof(bytes)};
    for (size_t i = 0; i < sizeof(chunks) / sizeof(chunks[0]); ++i) {
        board(RUNNING);
        make_app(SLOT_B_BASE);
        assert(send(make_bundle(true, RUNNING + 1u, true), chunks[i]) == LAUNCHCORE_OK);
        expect_app_pending();
        boot_applies_bootloader();
        expect_app_pending(); /* still to be tried, by the new bootloader */
    }
}

static void test_app_only_and_bootloader_only(void)
{
    board(RUNNING);
    make_app(SLOT_B_BASE);
    assert(send(make_bundle(false, 0u, true), 448u) == LAUNCHCORE_OK);
    expect_app_pending();
    launchcore_metadata_t md = metadata();
    assert((md.flags & LAUNCHCORE_METADATA_FLAG_BOOTLOADER_UPDATE_PENDING) == 0u);

    board(RUNNING);
    assert(send(make_bundle(true, RUNNING + 1u, false), 448u) == LAUNCHCORE_OK);
    md = metadata();
    assert(md.pending_slot == NONE && erases_b == 0u);
    boot_applies_bootloader();
}

/* The application may be newer than the bootloader under it: the version that
 * counts is the running one, not the one this code was built with. */
static void test_running_bootloader_version_decides(void)
{
    board(RUNNING - 1u);
    assert(send(make_bundle(true, RUNNING, false), 448u) == LAUNCHCORE_OK);
    launchcore_metadata_t md = metadata();
    assert((md.flags & LAUNCHCORE_METADATA_FLAG_BOOTLOADER_UPDATE_PENDING) != 0u);

    board(RUNNING + 1u);
    make_app(SLOT_B_BASE);
    assert(send(make_bundle(true, RUNNING + 1u, true), 448u) == LAUNCHCORE_OK);
    md = metadata();
    assert((md.flags & LAUNCHCORE_METADATA_FLAG_BOOTLOADER_UPDATE_PENDING) == 0u);
    expect_app_pending();
}

static void expect_nothing_armed(void)
{
    launchcore_metadata_t md = metadata();
    assert(md.pending_slot == NONE && md.confirmed_slot == A && erases_a == 0u);
    assert((md.flags & LAUNCHCORE_METADATA_FLAG_BOOTLOADER_UPDATE_PENDING) == 0u);
}

static void test_rejects(void)
{
    uint32_t size;
    board(RUNNING);
    make_app(SLOT_A_BASE); /* linked for the running slot: refused at its header */
    for (uint32_t chunk = 64u; chunk <= 448u; chunk += 384u) {
        size = make_bundle(true, RUNNING + 1u, true);
        uint32_t at = 0u;
        launchcore_status_t st = launchcore_bundle_update_begin(size);
        for (; st == LAUNCHCORE_OK && at < size; at += chunk) st = launchcore_bundle_update_write(bytes + at, chunk);
        assert(st == LAUNCHCORE_ERR_BAD_IMAGE && at < 2048u);
        assert(launchcore_bundle_update_abort() == LAUNCHCORE_OK);
        expect_nothing_armed();
    }

    make_app(SLOT_B_BASE);
    size = make_bundle(true, RUNNING + 1u, true);
    bytes[size - 1u] ^= 1u; /* damaged application: the bootloader waits too */
    assert(send(size, 448u) == LAUNCHCORE_ERR_BAD_IMAGE);
    expect_nothing_armed();
    size = make_bundle(true, RUNNING + 1u, true);
    bytes[256u + 100u] ^= 1u; /* damaged bootloader: the application waits too */
    assert(send(size, 448u) == LAUNCHCORE_ERR_BAD_IMAGE);
    expect_nothing_armed();
    size = make_bundle(true, RUNNING + 1u, true);
    bytes[20] ^= 1u; /* damaged header */
    assert(send(size, 448u) == LAUNCHCORE_ERR_BAD_IMAGE);
    expect_nothing_armed();

    /* A metadata write that fails arms neither. */
    size = make_bundle(true, RUNNING + 1u, true);
    assert(launchcore_bundle_update_begin(size) == LAUNCHCORE_OK);
    assert(launchcore_bundle_update_write(bytes, size) == LAUNCHCORE_OK);
    commits_fail = 1u;
    assert(launchcore_bundle_update_finish() == LAUNCHCORE_ERR_METADATA);
    commits_fail = 0u;
    expect_nothing_armed();
    assert(launchcore_bundle_update_abort() == LAUNCHCORE_OK);

    assert(launchcore_bundle_update_begin(SLOT_SIZE + STAGING_SIZE + 1u) == LAUNCHCORE_ERR_NO_SPACE);
    assert(send(make_bundle(true, RUNNING + 1u, true), 448u) == LAUNCHCORE_OK); /* usable afterwards */
    expect_app_pending();
}

int main(void)
{
    launchcore_storage_set_driver(&driver);
    test_combined();
    test_app_only_and_bootloader_only();
    test_running_bootloader_version_decides();
    test_rejects();
    return 0;
}
