/*
 * Host mock storage: 16 MiB of RAM-backed flash with the reference layout used
 * by the unit tests. Not part of firmware builds; LaunchCore's host build
 * links it into launchcore_core and makes it the default driver
 * (LAUNCHCORE_STORAGE_MOCK_FALLBACK) when no driver has been set.
 */
#include "launchcore/metadata.h"
#include "launchcore/storage.h"
#include <string.h>

#define MOCK_STORAGE_SIZE (16u * 1024u * 1024u)

static uint8_t mock_storage[MOCK_STORAGE_SIZE];
static const launchcore_storage_layout_t mock_layout = {
    .slot_a_base = 0x00000000u,
    .slot_a_size = 0x00400000u,
    .slot_b_base = 0x00400000u,
    .slot_b_size = 0x00400000u,
    .metadata0_base = 0x00F00000u,
    .metadata1_base = 0x00F10000u,
    .metadata_size = 0x00001000u,
    .bootloader_staging_base = 0x00C00000u,
    .bootloader_staging_size = 0x00100000u,
    .app_staging_base = 0x00800000u,
    .app_staging_size = 0x00400000u,
    .persistent_data_base = 0x00E00000u,
    .persistent_data_size = 0x00020000u,
    .persistent_data_erase_size = 0x00001000u,
    .persistent_data_write_size = 16u,
    .supports_xip = true,
    .provision_base = 0x00F20000u,
    .provision_size = 0x00001000u,
};

static bool range_ok(uint32_t addr, uint32_t len)
{
    return addr <= MOCK_STORAGE_SIZE && len <= MOCK_STORAGE_SIZE - addr;
}

static launchcore_storage_status_t mock_init(void)
{
    static bool initialized;
    if (!initialized) {
        memset(mock_storage, 0xFF, sizeof(mock_storage));
        initialized = true;
    }
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t mock_erase(uint32_t addr, uint32_t len)
{
    if (!range_ok(addr, len)) return LAUNCHCORE_STORAGE_ERR_RANGE;
    memset(&mock_storage[addr], 0xFF, len);
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t mock_write(uint32_t addr, const void *data, uint32_t len)
{
    if (data == NULL || !range_ok(addr, len)) return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (addr >= mock_layout.persistent_data_base &&
        addr < mock_layout.persistent_data_base + mock_layout.persistent_data_size &&
        addr % mock_layout.persistent_data_write_size != 0u) {
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    }
    memcpy(&mock_storage[addr], data, len);
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t mock_read(uint32_t addr, void *data, uint32_t len)
{
    if (data == NULL || !range_ok(addr, len)) return LAUNCHCORE_STORAGE_ERR_RANGE;
    memcpy(data, &mock_storage[addr], len);
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t mock_enable_memory_mapped(void) { return LAUNCHCORE_STORAGE_OK; }
static bool mock_is_executable_addr(uint32_t addr) { return range_ok(addr, 4u); }
static const launchcore_storage_layout_t *mock_layout_fn(void) { return &mock_layout; }

const launchcore_storage_driver_t launchcore_storage_mock_driver = {
    .init = mock_init,
    .erase = mock_erase,
    .write = mock_write,
    .read = mock_read,
    .enable_memory_mapped = mock_enable_memory_mapped,
    .is_executable_addr = mock_is_executable_addr,
    .layout = mock_layout_fn,
};
