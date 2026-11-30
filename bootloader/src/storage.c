#include "launchcore/metadata.h"
#include "launchcore/storage.h"
#include <stddef.h>

/*
 * Storage dispatch. A board registers its driver with
 * launchcore_storage_set_driver() before launchcore_storage_init(). Until then
 * every operation fails with LAUNCHCORE_STORAGE_ERR_INIT against an empty
 * layout. Host builds compiled with LAUNCHCORE_STORAGE_MOCK_FALLBACK fall back
 * to the RAM mock in storage_mock.c instead.
 */
static const launchcore_storage_driver_t *active_driver;

#ifdef LAUNCHCORE_STORAGE_MOCK_FALLBACK
extern const launchcore_storage_driver_t launchcore_storage_mock_driver;
#define LAUNCHCORE_STORAGE_FALLBACK (&launchcore_storage_mock_driver)
#else
static const launchcore_storage_layout_t null_layout;

static launchcore_storage_status_t null_init(void) { return LAUNCHCORE_STORAGE_ERR_INIT; }
static launchcore_storage_status_t null_erase(uint32_t addr, uint32_t len)
{
    (void)addr;
    (void)len;
    return LAUNCHCORE_STORAGE_ERR_INIT;
}
static launchcore_storage_status_t null_write(uint32_t addr, const void *data, uint32_t len)
{
    (void)addr;
    (void)data;
    (void)len;
    return LAUNCHCORE_STORAGE_ERR_INIT;
}
static launchcore_storage_status_t null_read(uint32_t addr, void *data, uint32_t len)
{
    (void)addr;
    (void)data;
    (void)len;
    return LAUNCHCORE_STORAGE_ERR_INIT;
}
static launchcore_storage_status_t null_enable_memory_mapped(void) { return LAUNCHCORE_STORAGE_ERR_INIT; }
static bool null_is_executable_addr(uint32_t addr)
{
    (void)addr;
    return false;
}
static const launchcore_storage_layout_t *null_layout_fn(void) { return &null_layout; }

static const launchcore_storage_driver_t null_driver = {
    .init = null_init,
    .erase = null_erase,
    .write = null_write,
    .read = null_read,
    .enable_memory_mapped = null_enable_memory_mapped,
    .is_executable_addr = null_is_executable_addr,
    .layout = null_layout_fn,
};
#define LAUNCHCORE_STORAGE_FALLBACK (&null_driver)
#endif

void launchcore_storage_set_driver(const launchcore_storage_driver_t *driver)
{
    active_driver = driver;
}

const launchcore_storage_driver_t *launchcore_storage_driver(void)
{
    return active_driver != NULL ? active_driver : LAUNCHCORE_STORAGE_FALLBACK;
}

launchcore_storage_status_t launchcore_storage_init(void)
{
    return launchcore_storage_driver()->init();
}

uint32_t launchcore_slot_base(launchcore_slot_id_t slot)
{
    const launchcore_storage_layout_t *layout = launchcore_storage_driver()->layout();
    return slot == LAUNCHCORE_SLOT_A ? layout->slot_a_base : layout->slot_b_base;
}

uint32_t launchcore_slot_size(launchcore_slot_id_t slot)
{
    const launchcore_storage_layout_t *layout = launchcore_storage_driver()->layout();
    return slot == LAUNCHCORE_SLOT_A ? layout->slot_a_size : layout->slot_b_size;
}

bool launchcore_storage_range_preserves_persistent(uint32_t addr, uint32_t len)
{
    const launchcore_storage_layout_t *layout = launchcore_storage_driver()->layout();
    if (layout->persistent_data_size == 0u || len == 0u) return true;
    uint64_t end = (uint64_t)addr + len;
    uint64_t persistent_end = (uint64_t)layout->persistent_data_base + layout->persistent_data_size;
    return end <= layout->persistent_data_base || persistent_end <= addr;
}
