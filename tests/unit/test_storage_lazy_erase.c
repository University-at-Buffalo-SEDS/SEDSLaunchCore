/*
 * Lazy (erase-on-first-write) slot erase through the routing driver.
 *
 * "Power loss" is modelled by launchcore_storage_route_configure(), which
 * resets every RAM bit exactly as a reboot does, while the mock flash keeps
 * its contents.
 */
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/recovery.h"
#include "launchcore/storage_route.h"
#include "launchcore/update.h"
#include "route_mock_backend.h"
#include <assert.h>
#include <string.h>

#define SECTOR 0x1000u
#define UNIT 16u
#define FLASH_SIZE 0x100000u
#define SLOT_SIZE 0x40000u

MOCK_BACKEND(nor, 0u, FLASH_SIZE, SECTOR, UNIT)

static const launchcore_storage_layout_t layout = {
    .slot_a_base = 0x00000u,
    .slot_a_size = SLOT_SIZE,
    .slot_b_base = 0x40000u,
    .slot_b_size = SLOT_SIZE,
    .metadata0_base = 0xF0000u,
    .metadata1_base = 0xF1000u,
    .metadata_size = 0x1000u,
    .slot_erase_size = SECTOR,
    .supports_xip = true,
};

/* One chip: the slots on a lazy route, metadata on an eager route. */
static const launchcore_storage_route_t routes[] = {
    {.base = 0x00000u, .size = 0x80000u, .driver = &nor_backend, .geometry = {SECTOR, UNIT},
        .flags = LAUNCHCORE_STORAGE_ROUTE_LAZY_ERASE | LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT},
    {.base = 0x80000u, .size = 0x80000u, .driver = &nor_backend, .geometry = {SECTOR, UNIT},
        .flags = LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT},
};
static const launchcore_storage_route_table_t table = {&layout, routes, 2u};
static const launchcore_storage_driver_t *const d = &launchcore_storage_route_driver;

static uint32_t erases_in(uint32_t addr, uint32_t len)
{
    uint32_t total = 0u;
    for (uint32_t s = addr / SECTOR; s < (addr + len) / SECTOR; ++s) total += nor_sector_erases[s];
    return total;
}

static void power_cycle(void)
{
    assert(launchcore_storage_route_configure(&table) == LAUNCHCORE_STORAGE_OK);
    launchcore_storage_set_driver(d);
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
    nor_reset_counters();
}

static void fill(uint8_t *buf, uint32_t len, uint8_t seed)
{
    for (uint32_t i = 0; i < len; ++i) buf[i] = (uint8_t)(i * 13u + seed);
}

static void test_erase_is_lazy_and_once(void)
{
    power_cycle();
    uint8_t buf[0x3000];
    fill(buf, sizeof(buf), 1u);
    /* Erasing the whole slot erases only its head sector now. */
    assert(d->erase(0u, SLOT_SIZE) == LAUNCHCORE_STORAGE_OK);
    assert(nor_erase_calls == 1u && nor_sector_erases[0] == 1u);
    assert(erases_in(SECTOR, SLOT_SIZE - SECTOR) == 0u);
    /* A write that starts mid-sector and straddles two sector boundaries
     * erases each touched sector exactly once, right before writing. */
    assert(d->write(0x800u, buf, 0x2000u) == LAUNCHCORE_STORAGE_OK);
    assert(nor_sector_erases[0] == 1u && nor_sector_erases[1] == 1u && nor_sector_erases[2] == 1u);
    assert(erases_in(3u * SECTOR, SLOT_SIZE - 3u * SECTOR) == 0u);
    /* Continuing inside already-erased sectors costs no further erase. */
    assert(d->write(0x2800u, buf, 0x400u) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x0u, buf, 0x800u) == LAUNCHCORE_STORAGE_OK); /* earlier, non-overlapping */
    assert(erases_in(0u, 3u * SECTOR) == 3u);
    /* Out of order across sectors: far sector first, then back. */
    assert(d->write(0x20000u, buf, 0x100u) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x5000u, buf, 0x100u) == LAUNCHCORE_STORAGE_OK);
    assert(nor_sector_erases[0x20] == 1u && nor_sector_erases[5] == 1u && nor_sector_erases[3] == 0u);
    assert(erases_in(0u, SLOT_SIZE) == 5u);
    assert(nor_dirty_writes == 0u);
    uint8_t back[0x2000];
    assert(d->read(0x800u, back, 0x2000u) == LAUNCHCORE_STORAGE_OK);
    assert(memcmp(back, buf, 0x2000u) == 0);
}

static void test_refusals(void)
{
    power_cycle();
    uint8_t buf[0x100];
    fill(buf, sizeof(buf), 2u);
    /* Before any erase in this session nothing in the slot is writable. */
    assert(d->write(0x40000u, buf, UNIT) == LAUNCHCORE_STORAGE_ERR_WRITE);
    assert(nor_write_calls == 0u && nor_erase_calls == 0u);
    assert(d->erase(0x40000u, 4u * SECTOR) == LAUNCHCORE_STORAGE_OK);
    /* Writes may not leave the armed range, even partly. */
    assert(d->write(0x43F80u, buf, 0x100u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    assert(nor_write_calls == 0u && nor_sector_erases[0x43] == 0u);
    /* Overwriting data written in this session would need a second erase. */
    assert(d->write(0x41000u, buf, 0x100u) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x41080u, buf, 0x100u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    assert(d->write(0x41000u, buf, UNIT) == LAUNCHCORE_STORAGE_ERR_WRITE);
    /* A refused straddling write erases nothing, not even its pending part. */
    assert(d->write(0x41F00u, buf, 0x100u) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x41F80u, buf, 0x100u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    assert(nor_sector_erases[0x42] == 0u);
    /* Geometry still applies on lazy routes. */
    assert(d->write(0x42008u, buf, UNIT) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(0x40800u, SECTOR) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(nor_dirty_writes == 0u);
    /* Re-erasing re-arms: the written sector is erased again before reuse. */
    assert(d->erase(0x40000u, 4u * SECTOR) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x41000u, buf, 0x100u) == LAUNCHCORE_STORAGE_OK);
    assert(nor_sector_erases[0x41] == 2u && nor_dirty_writes == 0u);
    /* The eager metadata route erases immediately and is not lazy-checked. */
    nor_reset_counters();
    assert(d->erase(0xF0000u, SECTOR) == LAUNCHCORE_STORAGE_OK);
    assert(nor_sector_erases[0xF0] == 1u);
}

static void test_power_loss_raw(void)
{
    uint8_t v1[0x3000];
    uint8_t v2[0x3000];
    fill(v1, sizeof(v1), 3u);
    fill(v2, sizeof(v2), 4u);
    /* Session 1: erase the slot, write part of an image, lose power. */
    power_cycle();
    assert(d->erase(0x40000u, SLOT_SIZE) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x40000u, v1, 0x2800u) == LAUNCHCORE_STORAGE_OK);
    power_cycle();
    /* After the reset nothing counts as erased: no write without a new erase. */
    assert(d->write(0x42800u, v2, UNIT) == LAUNCHCORE_STORAGE_ERR_WRITE);
    /* Session 2: every stale sector is erased before its rewrite. */
    assert(d->erase(0x40000u, SLOT_SIZE) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x40000u, v2, sizeof(v2)) == LAUNCHCORE_STORAGE_OK);
    assert(nor_dirty_writes == 0u);
    assert(erases_in(0x40000u, 3u * SECTOR) == 3u);
    assert(erases_in(0x43000u, SLOT_SIZE - 3u * SECTOR) == 0u);
    uint8_t back[0x3000];
    assert(d->read(0x40000u, back, sizeof(back)) == LAUNCHCORE_STORAGE_OK);
    assert(memcmp(back, v2, sizeof(back)) == 0);
}

#define PAYLOAD_SIZE (3u * SECTOR + 0x123u)
static uint8_t image[sizeof(launchcore_image_header_t) + PAYLOAD_SIZE];

static uint32_t make_image(uint32_t slot_base, uint8_t seed)
{
    launchcore_image_header_t header;
    uint8_t *payload = image + sizeof(header);
    fill(payload, PAYLOAD_SIZE, seed);
    memset(&header, 0, sizeof(header));
    header.magic = LAUNCHCORE_IMAGE_MAGIC;
    header.header_version = LAUNCHCORE_IMAGE_HEADER_VERSION;
    header.header_size = sizeof(header);
    header.image_size = PAYLOAD_SIZE;
    header.image_crc32 = launchcore_crc32(payload, PAYLOAD_SIZE);
    launchcore_sha256(payload, PAYLOAD_SIZE, header.image_sha256);
    header.image_flags = LAUNCHCORE_IMAGE_FLAG_APPLICATION;
    header.slot_base_addr = slot_base;
    header.vector_table_addr = slot_base + sizeof(header);
    header.entry_addr = slot_base + sizeof(header) + 1u;
    header.header_crc32 = launchcore_image_header_crc(&header);
    memcpy(image, &header, sizeof(header));
    return (uint32_t)sizeof(image);
}

/* 0x210-byte chunks: unit aligned, never sector aligned, so chunks straddle. */
static void stream(launchcore_status_t (*write)(const void *, size_t), uint32_t from, uint32_t to)
{
    for (uint32_t off = from; off < to; off += 0x210u) {
        uint32_t len = to - off < 0x210u ? to - off : 0x210u;
        assert(write(image + off, len) == LAUNCHCORE_OK);
    }
}

static launchcore_status_t recovery_write(const void *data, size_t len)
{
    return launchcore_recovery_install_write(data, len) == LAUNCHCORE_RECOVERY_OK ? LAUNCHCORE_OK
                                                                                   : LAUNCHCORE_ERR_FLASH;
}

static void test_update_after_interruption(void)
{
    /* Blank metadata targets Slot A. Plant garbage far in the slot tail: it
     * must stay untouched and irrelevant to validation. */
    power_cycle();
    uint8_t junk[64];
    memset(junk, 0x00, sizeof(junk));
    nor_poke(0x30000u, junk, sizeof(junk));

    uint32_t size = make_image(0u, 5u);
    launchcore_update_info_t info;
    memset(&info, 0, sizeof(info));
    info.image_size = size;
    assert(launchcore_update_begin(&info) == LAUNCHCORE_OK);
    assert(erases_in(0u, SLOT_SIZE) == 1u && nor_sector_erases[0] == 1u);
    stream(launchcore_update_write, 0u, 0x2200u);
    launchcore_metadata_t md;
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    assert(launchcore_metadata_slot_state(&md, LAUNCHCORE_SLOT_A) == LAUNCHCORE_SLOT_WRITING);
    /* Power loss. The update library's own RAM state cannot be reset from a
     * test, so abort it (Slot A becomes BAD, which is equally unbootable). */
    power_cycle();
    assert(launchcore_update_abort() == LAUNCHCORE_OK);

    /* Retry with a different image: stale bytes of attempt 1 sit in sectors
     * 0-2; each is erased before its rewrite and the image validates. */
    size = make_image(0u, 6u);
    info.image_size = size;
    assert(launchcore_update_begin(&info) == LAUNCHCORE_OK);
    stream(launchcore_update_write, 0u, size);
    assert(launchcore_update_finish() == LAUNCHCORE_OK);
    assert(nor_dirty_writes == 0u);
    uint32_t touched = (size + SECTOR - 1u) / SECTOR;
    for (uint32_t s = 0; s < touched; ++s) assert(nor_sector_erases[s] == 1u);
    assert(erases_in(touched * SECTOR, SLOT_SIZE - touched * SECTOR) == 0u);
    uint8_t back[64];
    assert(d->read(0x30000u, back, sizeof(back)) == LAUNCHCORE_STORAGE_OK && memcmp(back, junk, 64u) == 0);
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    assert(md.pending_slot == LAUNCHCORE_SLOT_A);

    /* The recovery install path is lazy too (Slot A again). */
    power_cycle();
    size = make_image(0u, 7u);
    assert(launchcore_recovery_install_begin(size) == LAUNCHCORE_RECOVERY_OK);
    assert(erases_in(0u, SLOT_SIZE) == 1u);
    stream(recovery_write, 0u, size);
    assert(launchcore_recovery_install_finish() == LAUNCHCORE_RECOVERY_OK);
    for (uint32_t s = 0; s < touched; ++s) assert(nor_sector_erases[s] == 1u);
    assert(erases_in(touched * SECTOR, SLOT_SIZE - touched * SECTOR) == 0u);
    assert(nor_dirty_writes == 0u);
}

static void test_sector_bound(void)
{
    /* A lazy region larger than LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS is refused
     * up front, and update begin then fails cleanly without erasing. */
    launchcore_storage_route_t big[1] = {routes[0]};
    big[0].size = (LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS + 1u) * SECTOR;
    launchcore_storage_route_table_t t = {&layout, big, 1u};
    nor_reset_counters();
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_ERR_INIT);
    launchcore_update_info_t info;
    memset(&info, 0, sizeof(info));
    info.image_size = 0x1000u;
    assert(launchcore_update_begin(&info) == LAUNCHCORE_ERR_FLASH);
    assert(nor_erase_calls == 0u && nor_write_calls == 0u);
    big[0].size = LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS * SECTOR;
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_OK);
}

int main(void)
{
    test_erase_is_lazy_and_once();
    test_refusals();
    test_power_loss_raw();
    test_update_after_interruption();
    test_sector_bound();
    return 0;
}
