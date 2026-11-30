/*
 * The H7 Prototype storage map (H7-Prototype/Bootloader/board_config.h and
 * storage_board.c) expressed as a route table over mock backends:
 *
 *   internal flash 0x08000000, 1 MiB, 128 KiB sectors, 32-byte flash words,
 *     no re-program, writable: metadata x2, persistent store, bootloader staging
 *   HyperFlash     0x90000000, 64 MiB, 256 KiB sectors, 16-byte ECC units
 *     (final partial unit padded with 0xFF), lazy slot erase, XIP,
 *     writable: slot A, slot B
 */
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/storage_route.h"
#include "launchcore/update.h"
#include "route_mock_backend.h"
#include <assert.h>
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
#define BOOTLOADER_SIZE 0x00020000u
#define HF_BASE 0x90000000u
#define HF_SIZE 0x04000000u
#define HF_SECTOR 0x00040000u
#define HF_ECC_UNIT 16u
#define SLOT_A_BASE 0x90040000u
#define SLOT_B_BASE 0x91040000u
#define SLOT_SIZE 0x01000000u
#define IMAGE_HEADER_BYTES 0x400u

MOCK_BACKEND(internal, INTERNAL_BASE, INTERNAL_SIZE, INTERNAL_SECTOR, INTERNAL_WORD)
MOCK_BACKEND(hf, HF_BASE, HF_SIZE, HF_SECTOR, HF_ECC_UNIT)

static const launchcore_storage_layout_t h7_layout = {
    .slot_a_base = SLOT_A_BASE,
    .slot_a_size = SLOT_SIZE,
    .slot_b_base = SLOT_B_BASE,
    .slot_b_size = SLOT_SIZE,
    .metadata0_base = METADATA0_BASE,
    .metadata1_base = METADATA1_BASE,
    .metadata_size = METADATA_BYTES,
    .bootloader_base = INTERNAL_BASE,
    .bootloader_size = BOOTLOADER_SIZE,
    .bootloader_staging_base = BL_STAGING_BASE,
    .bootloader_staging_size = BL_STAGING_SIZE,
    .persistent_data_base = PERSIST_BASE,
    .persistent_data_size = PERSIST_SIZE,
    .persistent_data_erase_size = INTERNAL_SECTOR,
    .persistent_data_write_size = INTERNAL_WORD,
    .slot_erase_size = HF_SECTOR,
    .supports_xip = true,
};

static const launchcore_storage_window_t internal_writable[] = {
    {METADATA0_BASE, METADATA_BYTES},
    {METADATA1_BASE, METADATA_BYTES},
    {PERSIST_BASE, PERSIST_SIZE},
    {BL_STAGING_BASE, BL_STAGING_SIZE},
};
static const launchcore_storage_window_t hf_writable[] = {
    {SLOT_A_BASE, SLOT_SIZE},
    {SLOT_B_BASE, SLOT_SIZE},
};
static uint32_t internal_words[LAUNCHCORE_STORAGE_ROUTE_UNIT_MAP_WORDS(INTERNAL_SIZE, INTERNAL_WORD)];

static const launchcore_storage_route_t h7_routes[] = {
    {
        .base = INTERNAL_BASE,
        .size = INTERNAL_SIZE,
        .driver = &internal_backend,
        .geometry = {INTERNAL_SECTOR, INTERNAL_WORD},
        .flags = LAUNCHCORE_STORAGE_ROUTE_NO_REPROGRAM | LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT,
        .writable = internal_writable,
        .writable_count = 4u,
        .unit_map = internal_words,
    },
    {
        .base = HF_BASE,
        .size = HF_SIZE,
        .driver = &hf_backend,
        .geometry = {HF_SECTOR, HF_ECC_UNIT},
        .flags = LAUNCHCORE_STORAGE_ROUTE_LAZY_ERASE | LAUNCHCORE_STORAGE_ROUTE_NO_REPROGRAM |
                 LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT | LAUNCHCORE_STORAGE_ROUTE_MEMORY_MAPPED,
        .writable = hf_writable,
        .writable_count = 2u,
    },
};
static const launchcore_storage_route_table_t h7_table = {&h7_layout, h7_routes, 2u};
static const launchcore_storage_driver_t *const d = &launchcore_storage_route_driver;

#define PAYLOAD_SIZE (300u * 1024u + 7u) /* crosses the slot's second sector */
static uint8_t image[IMAGE_HEADER_BYTES + PAYLOAD_SIZE];

static uint32_t make_image(uint32_t slot_base)
{
    uint8_t *payload = image + IMAGE_HEADER_BYTES;
    for (uint32_t i = 0; i < PAYLOAD_SIZE; ++i) payload[i] = (uint8_t)(i * 29u + 3u);
    launchcore_image_header_t header;
    memset(image, 0, IMAGE_HEADER_BYTES);
    memset(&header, 0, sizeof(header));
    header.magic = LAUNCHCORE_IMAGE_MAGIC;
    header.header_version = LAUNCHCORE_IMAGE_HEADER_VERSION;
    header.header_size = IMAGE_HEADER_BYTES;
    header.image_size = PAYLOAD_SIZE;
    header.image_crc32 = launchcore_crc32(payload, PAYLOAD_SIZE);
    launchcore_sha256(payload, PAYLOAD_SIZE, header.image_sha256);
    header.image_flags = LAUNCHCORE_IMAGE_FLAG_APPLICATION | LAUNCHCORE_IMAGE_FLAG_XIP;
    header.slot_base_addr = slot_base;
    header.vector_table_addr = slot_base + IMAGE_HEADER_BYTES;
    header.entry_addr = slot_base + IMAGE_HEADER_BYTES + 0x101u;
    header.header_crc32 = launchcore_image_header_crc(&header);
    memcpy(image, &header, sizeof(header));
    return (uint32_t)sizeof(image);
}

static uint32_t hf_erases_in(uint32_t addr, uint32_t len)
{
    uint32_t total = 0u;
    for (uint32_t s = (addr - HF_BASE) / HF_SECTOR; s < (addr - HF_BASE + len) / HF_SECTOR; ++s)
        total += hf_sector_erases[s];
    return total;
}

int main(void)
{
    assert(launchcore_storage_route_configure(&h7_table) == LAUNCHCORE_STORAGE_OK);
    launchcore_storage_set_driver(d);
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
    assert(internal_init_calls == 1u && hf_init_calls == 1u);
    assert(launchcore_slot_base(LAUNCHCORE_SLOT_A) == SLOT_A_BASE);
    assert(launchcore_slot_base(LAUNCHCORE_SLOT_B) == SLOT_B_BASE);
    memset(internal_inv, 0, sizeof(internal_inv)); /* factory-erased internal flash */

    /* Write protection matches storage_board.c: the bootloader, the reserved
     * first HyperFlash sector and the space past slot B are read-only. */
    uint8_t word[INTERNAL_WORD];
    memset(word, 0x42, sizeof(word));
    assert(d->erase(INTERNAL_BASE, INTERNAL_SECTOR) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(INTERNAL_BASE, word, sizeof(word)) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(0x080C0000u, INTERNAL_SECTOR) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(HF_BASE, HF_SECTOR) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(SLOT_B_BASE + SLOT_SIZE, HF_SECTOR) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(internal_erase_calls == 0u && hf_erase_calls == 0u);
    /* Reads cover both devices, never the hole between or past them. */
    assert(d->read(INTERNAL_BASE, word, sizeof(word)) == LAUNCHCORE_STORAGE_OK);
    assert(d->read(INTERNAL_BASE + INTERNAL_SIZE, word, 1u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->read(INTERNAL_BASE + INTERNAL_SIZE - 16u, word, 32u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->read(HF_BASE - 16u, word, 32u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->read(HF_BASE + HF_SIZE - 32u, word, 32u) == LAUNCHCORE_STORAGE_OK);
    assert(d->read(HF_BASE + HF_SIZE, word, 1u) == LAUNCHCORE_STORAGE_ERR_RANGE);

    /* Internal flash words: 32-byte aligned, programmed once per erase. */
    assert(d->erase(BL_STAGING_BASE, BL_STAGING_SIZE) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(BL_STAGING_BASE + 16u, word, 16u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(BL_STAGING_BASE, word, 20u) == LAUNCHCORE_STORAGE_OK); /* padded word */
    assert(d->write(BL_STAGING_BASE, word, 32u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    uint8_t ff[INTERNAL_WORD];
    memset(ff, 0xFF, sizeof(ff));
    assert(d->write(BL_STAGING_BASE + 32u, ff, 32u) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(BL_STAGING_BASE + 32u, word, 32u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    assert(internal_dirty_writes == 0u);

    /* Metadata lives in internal flash. */
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK && md.sequence == 3u);
    assert(internal_dirty_writes == 0u);

    /* A full application update into Slot A over HyperFlash, 4 KiB chunks
     * with a padded final ECC unit; only touched sectors are erased. */
    uint32_t size = make_image(SLOT_A_BASE);
    launchcore_update_info_t info;
    memset(&info, 0, sizeof(info));
    info.image_size = size;
    hf_reset_counters();
    assert(launchcore_update_begin(&info) == LAUNCHCORE_OK);
    assert(hf_erase_calls == 1u && hf_erases_in(SLOT_A_BASE, HF_SECTOR) == 1u);
    for (uint32_t off = 0; off < size; off += 4096u) {
        uint32_t len = size - off < 4096u ? size - off : 4096u;
        assert(launchcore_update_write(image + off, len) == LAUNCHCORE_OK);
    }
    assert(launchcore_update_finish() == LAUNCHCORE_OK);
    assert(hf_erases_in(SLOT_A_BASE, 2u * HF_SECTOR) == 2u);
    assert(hf_erases_in(SLOT_A_BASE + 2u * HF_SECTOR, SLOT_SIZE - 2u * HF_SECTOR) == 0u);
    assert(hf_erases_in(SLOT_B_BASE, SLOT_SIZE) == 0u);
    assert(hf_dirty_writes == 0u);
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    assert(md.pending_slot == LAUNCHCORE_SLOT_A);

    /* XIP and executable checks go to the HyperFlash backend only. */
    internal_reset_counters();
    hf_reset_counters();
    assert(d->enable_memory_mapped() == LAUNCHCORE_STORAGE_OK);
    assert(hf_mmap_calls == 1u && internal_mmap_calls == 0u);
    assert(d->is_executable_addr(SLOT_A_BASE + IMAGE_HEADER_BYTES));
    assert(!d->is_executable_addr(0x20000000u));
    return 0;
}
