#include "launchcore/boot_info.h"
#include "launchcore/metadata.h"
#include "launchcore/platform.h"
#include <assert.h>
#include <stddef.h>
#include <string.h>

/* The location the linker script would reserve (NOLOAD) in firmware. */
_Alignas(8) uint8_t __launchcore_boot_info_start[LAUNCHCORE_BOOT_INFO_REGION_SIZE];

/* H7-Prototype's board-specific facts, formerly board_boot_mailbox_t. */
#define H7_BOOT_BOARD_TAG 0x48374250u /* "H7BP" */
#define H7_EXT_FLAG_CLOCKS_DEGRADED (1u << LAUNCHCORE_BOOT_INFO_EXT_BOARD_SHIFT)
typedef struct {
    uint32_t flash_hlcr;
    uint32_t ram_hlcr;
    uint8_t flash_cmd_lo_index;
    uint8_t flash_read_lo_index;
    uint8_t reserved[2];
} h7_boot_board_data_t;
_Static_assert(sizeof(h7_boot_board_data_t) <= LAUNCHCORE_BOOT_INFO_BOARD_DATA_SIZE, "fits");

static uint32_t g_reset_reason = 0x0C000000u;
static bool g_hyperram_ok = true;

uint32_t platform_get_reset_reason(void)
{
    return g_reset_reason;
}

void platform_boot_info_fill(launchcore_boot_info_t *info)
{
    info->ext_mem_flags = LAUNCHCORE_BOOT_INFO_EXT_FLASH_OK |
        (g_hyperram_ok ? LAUNCHCORE_BOOT_INFO_EXT_RAM_OK : 0u) | H7_EXT_FLAG_CLOCKS_DEGRADED;
    const h7_boot_board_data_t board = {
        .flash_hlcr = 0x00330A12u, .ram_hlcr = 0x00220704u,
        .flash_cmd_lo_index = 1u, .flash_read_lo_index = 0u,
    };
    assert(launchcore_boot_info_set_board_data(info, H7_BOOT_BOARD_TAG, &board, sizeof(board)));
}

static void make_header(launchcore_image_header_t *header, uint32_t slot_base)
{
    memset(header, 0, sizeof(*header));
    header->version_major = 1u;
    header->version_minor = 4u;
    header->version_patch = 2u;
    header->version_build = 9u;
    header->image_flags = LAUNCHCORE_IMAGE_FLAG_XIP;
    header->slot_base_addr = slot_base;
    header->vector_table_addr = slot_base + 0x400u;
}

/* Recompute the CRC after a deliberate edit, so only the edited check fails. */
static void reseal(uint8_t *block, size_t size)
{
    uint32_t crc = launchcore_boot_info_crc(block, size);
    memcpy(block + offsetof(launchcore_boot_info_t, crc32), &crc, sizeof(crc));
}

static void test_publish_round_trip_with_board_payload(void)
{
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    launchcore_metadata_set_slot_state(&md, LAUNCHCORE_SLOT_A, LAUNCHCORE_SLOT_CONFIRMED);
    launchcore_metadata_set_slot_state(&md, LAUNCHCORE_SLOT_B, LAUNCHCORE_SLOT_PENDING);
    md.confirmed_slot = LAUNCHCORE_SLOT_A;
    md.pending_slot = LAUNCHCORE_SLOT_B;
    md.boot_attempts = 1u;
    launchcore_image_header_t header;
    make_header(&header, 0x91040000u);

    memset(__launchcore_boot_info_start, 0xA5, sizeof(__launchcore_boot_info_start));
    launchcore_boot_info_publish(&md, LAUNCHCORE_SLOT_B, true, &header);

    launchcore_boot_info_t info;
    assert(launchcore_boot_info_read(&info) == LAUNCHCORE_BOOT_INFO_OK);
    assert(info.magic == LAUNCHCORE_BOOT_INFO_MAGIC);
    assert(info.version_major == LAUNCHCORE_BOOT_INFO_VERSION_MAJOR);
    assert(info.version_minor == LAUNCHCORE_BOOT_INFO_VERSION_MINOR);
    assert(info.size == sizeof(launchcore_boot_info_t));
    assert(info.bootloader_version == LAUNCHCORE_BOOTLOADER_VERSION);
    assert(info.reset_reason == 0x0C000000u);
    assert(info.booted_slot == LAUNCHCORE_SLOT_B);
    assert(info.boot_flags == (LAUNCHCORE_BOOT_INFO_FLAG_TRIAL | LAUNCHCORE_BOOT_INFO_FLAG_XIP));
    assert(info.boot_attempts == 1u);
    assert(info.max_boot_attempts == md.max_boot_attempts);
    assert(info.image_version == 0x01040209u);
    assert(info.slot_base_addr == 0x91040000u);
    assert(info.vector_table_addr == 0x91040400u);
    assert((info.ext_mem_flags & LAUNCHCORE_BOOT_INFO_EXT_RAM_OK) != 0u);
    assert((info.ext_mem_flags & LAUNCHCORE_BOOT_INFO_EXT_FLASH_OK) != 0u);
    assert((info.ext_mem_flags & H7_EXT_FLAG_CLOCKS_DEGRADED) != 0u);
    for (size_t i = 0; i < sizeof(info.reserved) / sizeof(info.reserved[0]); ++i) {
        assert(info.reserved[i] == 0u);
    }
    /* Bytes after the block in the reservation are left alone. */
    assert(__launchcore_boot_info_start[sizeof(launchcore_boot_info_t)] == 0xA5u);

    h7_boot_board_data_t board;
    assert(launchcore_boot_info_get_board_data(&info, H7_BOOT_BOARD_TAG, &board, sizeof(board)));
    assert(board.flash_hlcr == 0x00330A12u);
    assert(board.ram_hlcr == 0x00220704u);
    assert(board.flash_cmd_lo_index == 1u && board.flash_read_lo_index == 0u);
    assert(!launchcore_boot_info_get_board_data(&info, 0x12345678u, &board, sizeof(board)));
    assert(!launchcore_boot_info_get_board_data(&info, H7_BOOT_BOARD_TAG, &board,
        LAUNCHCORE_BOOT_INFO_BOARD_DATA_SIZE + 1u));
}

static void test_confirmed_boot_without_external_ram(void)
{
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    launchcore_metadata_set_slot_state(&md, LAUNCHCORE_SLOT_A, LAUNCHCORE_SLOT_CONFIRMED);
    md.confirmed_slot = LAUNCHCORE_SLOT_A;
    launchcore_image_header_t header;
    make_header(&header, 0x90040000u);
    header.image_flags = 0u;
    g_hyperram_ok = false;
    launchcore_boot_info_publish(&md, LAUNCHCORE_SLOT_A, false, &header);
    g_hyperram_ok = true;

    launchcore_boot_info_t info;
    assert(launchcore_boot_info_read(&info) == LAUNCHCORE_BOOT_INFO_OK);
    assert(info.booted_slot == LAUNCHCORE_SLOT_A);
    assert(info.boot_flags == LAUNCHCORE_BOOT_INFO_FLAG_CONFIRMED);
    assert(info.boot_attempts == 0u);
    assert((info.ext_mem_flags & LAUNCHCORE_BOOT_INFO_EXT_RAM_OK) == 0u);
}

static void test_corruption_is_rejected(void)
{
    launchcore_boot_info_t info;
    launchcore_boot_info_init(&info);
    _Alignas(8) uint8_t good[LAUNCHCORE_BOOT_INFO_REGION_SIZE];
    _Alignas(8) uint8_t block[LAUNCHCORE_BOOT_INFO_REGION_SIZE];
    memset(good, 0, sizeof(good));
    assert(launchcore_boot_info_write(good, sizeof(good), &info));
    launchcore_boot_info_t out;
    assert(launchcore_boot_info_parse(good, sizeof(good), &out) == LAUNCHCORE_BOOT_INFO_OK);

    /* Any flipped bit inside the block, the CRC field included. */
    for (size_t i = 0; i < sizeof(launchcore_boot_info_t); ++i) {
        memcpy(block, good, sizeof(block));
        block[i] ^= 0x10u;
        assert(launchcore_boot_info_parse(block, sizeof(block), &out) != LAUNCHCORE_BOOT_INFO_OK);
    }
    /* Cold RAM. */
    memset(block, 0, sizeof(block));
    assert(launchcore_boot_info_parse(block, sizeof(block), &out) == LAUNCHCORE_BOOT_INFO_ERR_MAGIC);
    memset(block, 0xFF, sizeof(block));
    assert(launchcore_boot_info_parse(block, sizeof(block), &out) == LAUNCHCORE_BOOT_INFO_ERR_MAGIC);

    /* Specific checks, each with a CRC that matches the edit. */
    memcpy(block, good, sizeof(block));
    block[0] ^= 0x01u;
    reseal(block, sizeof(launchcore_boot_info_t));
    assert(launchcore_boot_info_parse(block, sizeof(block), &out) == LAUNCHCORE_BOOT_INFO_ERR_MAGIC);

    memcpy(block, good, sizeof(block));
    block[offsetof(launchcore_boot_info_t, version_major)] = 2u;
    reseal(block, sizeof(launchcore_boot_info_t));
    assert(launchcore_boot_info_parse(block, sizeof(block), &out) == LAUNCHCORE_BOOT_INFO_ERR_VERSION);

    memcpy(block, good, sizeof(block));
    uint16_t size = 64u;
    memcpy(block + offsetof(launchcore_boot_info_t, size), &size, sizeof(size));
    reseal(block, size);
    assert(launchcore_boot_info_parse(block, sizeof(block), &out) == LAUNCHCORE_BOOT_INFO_ERR_SIZE);

    memcpy(block, good, sizeof(block));
    size = (uint16_t)(sizeof(block) + 8u);
    memcpy(block + offsetof(launchcore_boot_info_t, size), &size, sizeof(size));
    assert(launchcore_boot_info_parse(block, sizeof(block), &out) == LAUNCHCORE_BOOT_INFO_ERR_SIZE);

    assert(launchcore_boot_info_parse(good, LAUNCHCORE_BOOT_INFO_SIZE_V1_0 - 1u, &out) ==
        LAUNCHCORE_BOOT_INFO_ERR_SIZE);
    /* A 1.1 block needs its whole size in the reservation. */
    assert(launchcore_boot_info_parse(good, LAUNCHCORE_BOOT_INFO_SIZE_V1_0, &out) == LAUNCHCORE_BOOT_INFO_ERR_SIZE);
    assert(launchcore_boot_info_parse(good, LAUNCHCORE_BOOT_INFO_SIZE_V1_1, &out) == LAUNCHCORE_BOOT_INFO_OK);
    assert(launchcore_boot_info_parse(NULL, sizeof(block), &out) == LAUNCHCORE_BOOT_INFO_ERR_ARG);
    assert(launchcore_boot_info_parse(good, sizeof(good), NULL) == LAUNCHCORE_BOOT_INFO_ERR_ARG);
    assert(!launchcore_boot_info_write(block, LAUNCHCORE_BOOT_INFO_SIZE_V1_0 - 1u, &info));
}

/* 1.1 thermal fields: present in a 1.1 block, absent (zero, has_field false)
 * in a 1.0 one, and a region made for 1.0 gets the 1.0 part. */
static void test_thermal_fields_of_version_1_1(void)
{
    assert(sizeof(launchcore_boot_info_t) == LAUNCHCORE_BOOT_INFO_SIZE_V1_1);
    assert(LAUNCHCORE_BOOT_INFO_VERSION_MINOR == 1u);
    launchcore_boot_info_t info;
    launchcore_boot_info_init(&info);
    assert(info.thermal_temp_dc == INT16_MIN && info.thermal_max_dc == INT16_MIN && info.thermal_flags == 0u);
    info.thermal_temp_dc = 973;
    info.thermal_max_dc = 1012;
    info.thermal_step = 2u;
    info.thermal_steps = 5u;
    info.thermal_flags = 0x13u;
    _Alignas(8) uint8_t block[LAUNCHCORE_BOOT_INFO_REGION_SIZE];
    launchcore_boot_info_t out;
    assert(launchcore_boot_info_write(block, sizeof(block), &info));
    assert(launchcore_boot_info_parse(block, sizeof(block), &out) == LAUNCHCORE_BOOT_INFO_OK);
    assert(out.size == LAUNCHCORE_BOOT_INFO_SIZE_V1_1 && out.version_minor == 1u);
    assert(launchcore_boot_info_has_field(&out, LAUNCHCORE_BOOT_INFO_SIZE_V1_1));
    assert(out.thermal_temp_dc == 973 && out.thermal_max_dc == 1012 && out.thermal_step == 2u &&
        out.thermal_steps == 5u && out.thermal_flags == 0x13u);

    /* A 96-byte region: the 1.0 part, readable, thermal fields absent. */
    memset(block, 0xEE, sizeof(block));
    assert(launchcore_boot_info_write(block, LAUNCHCORE_BOOT_INFO_SIZE_V1_0, &info));
    assert(block[LAUNCHCORE_BOOT_INFO_SIZE_V1_0] == 0xEEu); /* nothing past the region */
    assert(launchcore_boot_info_parse(block, sizeof(block), &out) == LAUNCHCORE_BOOT_INFO_OK);
    assert(out.size == LAUNCHCORE_BOOT_INFO_SIZE_V1_0 && out.version_minor == 0u);
    assert(!launchcore_boot_info_has_field(&out, LAUNCHCORE_BOOT_INFO_SIZE_V1_1));
    assert(out.thermal_temp_dc == 0 && out.thermal_steps == 0u && out.thermal_flags == 0u);
}

static void test_newer_minor_version_with_larger_size_is_accepted(void)
{
    /* A 1.2 writer appended 16 bytes of fields this reader does not know. */
    launchcore_boot_info_t info;
    launchcore_boot_info_init(&info);
    info.booted_slot = LAUNCHCORE_SLOT_B;
    info.board_tag = H7_BOOT_BOARD_TAG;
    _Alignas(8) uint8_t block[LAUNCHCORE_BOOT_INFO_REGION_SIZE];
    memset(block, 0, sizeof(block));
    memcpy(block, &info, sizeof(info));
    const uint16_t size = (uint16_t)(sizeof(info) + 16u);
    block[offsetof(launchcore_boot_info_t, version_minor)] = 2u;
    memcpy(block + offsetof(launchcore_boot_info_t, size), &size, sizeof(size));
    for (size_t i = sizeof(info); i < size; ++i) block[i] = (uint8_t)(0xC0u + i);
    reseal(block, size);

    launchcore_boot_info_t out;
    assert(launchcore_boot_info_parse(block, sizeof(block), &out) == LAUNCHCORE_BOOT_INFO_OK);
    assert(out.version_minor == 2u);
    assert(out.size == size);
    assert(out.booted_slot == LAUNCHCORE_SLOT_B);
    assert(out.board_tag == H7_BOOT_BOARD_TAG);
    assert(launchcore_boot_info_has_field(&out, offsetof(launchcore_boot_info_t, reserved)));
    assert(launchcore_boot_info_has_field(&out, sizeof(launchcore_boot_info_t)));
    assert(!launchcore_boot_info_has_field(&out, sizeof(launchcore_boot_info_t) + 4u));

    /* The appended bytes are covered by the CRC. */
    block[size - 1u] ^= 0x01u;
    assert(launchcore_boot_info_parse(block, sizeof(block), &out) == LAUNCHCORE_BOOT_INFO_ERR_CRC);
    block[size - 1u] ^= 0x01u;
    /* ... and must fit in the reservation the reader was given. */
    assert(launchcore_boot_info_parse(block, sizeof(info) + 8u, &out) == LAUNCHCORE_BOOT_INFO_ERR_SIZE);
}

static void test_board_data_limits(void)
{
    launchcore_boot_info_t info;
    launchcore_boot_info_init(&info);
    uint8_t too_big[LAUNCHCORE_BOOT_INFO_BOARD_DATA_SIZE + 1u] = { 0 };
    assert(!launchcore_boot_info_set_board_data(&info, 1u, too_big, sizeof(too_big)));
    assert(info.board_tag == 0u);
    const uint8_t bytes[3] = { 1u, 2u, 3u };
    memset(info.board_data, 0xEE, sizeof(info.board_data));
    assert(launchcore_boot_info_set_board_data(&info, 7u, bytes, sizeof(bytes)));
    assert(info.board_tag == 7u && info.board_data[2] == 3u && info.board_data[3] == 0u);
    uint8_t back[3];
    assert(!launchcore_boot_info_get_board_data(&info, 0u, back, sizeof(back)));
    info.board_tag = 0u;
    assert(!launchcore_boot_info_get_board_data(&info, 0u, back, sizeof(back)));
}

int main(void)
{
    test_publish_round_trip_with_board_payload();
    test_confirmed_boot_without_external_ram();
    test_corruption_is_rejected();
    test_newer_minor_version_with_larger_size_is_accepted();
    test_thermal_fields_of_version_1_1();
    test_board_data_limits();
    return 0;
}
