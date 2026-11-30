/*
 * Storage for the STM32H7 HyperBus template:
 *   internal flash  metadata x2, persistent store, bootloader staging
 *                   (launchcore_stm32h7_flash_storage_driver)
 *   HyperFlash      slot A, slot B, execute in place
 *                   (launchcore_hyperflash_storage_driver)
 */
#include "board_config.h"
#include "launchcore/drivers/hyperbus.h"
#include "launchcore/drivers/hyperflash_storage.h"
#include "launchcore/drivers/stm32h7_flash.h"
#include "launchcore/storage.h"

#include <stddef.h>

static const launchcore_storage_layout_t layout = {
    .slot_a_base = BOARD_SLOT_A_BASE,
    .slot_a_size = BOARD_SLOT_A_SIZE,
    .slot_b_base = BOARD_SLOT_B_BASE,
    .slot_b_size = BOARD_SLOT_B_SIZE,
    .metadata0_base = BOARD_METADATA0_BASE,
    .metadata1_base = BOARD_METADATA1_BASE,
    .metadata_size = BOARD_METADATA_BYTES,
    .bootloader_base = LAUNCHCORE_INTERNAL_FLASH_BASE,
    .bootloader_size = LAUNCHCORE_BOOTLOADER_SIZE,
    .bootloader_staging_base = BOARD_BOOTLOADER_STAGING_BASE,
    .bootloader_staging_size = BOARD_BOOTLOADER_STAGING_SIZE,
    .app_staging_base = 0u,
    .app_staging_size = 0u,
    .persistent_data_base = BOARD_PERSIST_BASE,
    .persistent_data_size = BOARD_PERSIST_SIZE,
    .persistent_data_erase_size = BOARD_INTERNAL_SECTOR_BYTES,
    .persistent_data_write_size = BOARD_INTERNAL_WRITE_BYTES,
    .slot_erase_size = BOARD_HYPERFLASH_SECTOR_BYTES,
    .slot_b_is_delta = false,
    .supports_xip = true,
};

/* Internal flash: the bootloader sector is not writable through storage
 * (the self-update rewrites it from RAM). */
static const launchcore_region_t internal_writable[] = {
    {BOARD_METADATA0_BASE, BOARD_METADATA_BYTES},
    {BOARD_METADATA1_BASE, BOARD_METADATA_BYTES},
    {BOARD_PERSIST_BASE, BOARD_PERSIST_SIZE},
    {BOARD_BOOTLOADER_STAGING_BASE, BOARD_BOOTLOADER_STAGING_SIZE},
};

static const launchcore_region_t external_writable[] = {
    {BOARD_SLOT_A_BASE, BOARD_SLOT_A_SIZE},
    {BOARD_SLOT_B_BASE, BOARD_SLOT_B_SIZE},
};

static const launchcore_region_t external_executable[] = {
    {BOARD_VECTOR_TABLE, BOARD_SLOT_A_SIZE - BOARD_IMAGE_HEADER_BYTES},
    {BOARD_SLOT_B_VECTOR_TABLE, BOARD_SLOT_B_SIZE - BOARD_IMAGE_HEADER_BYTES},
};

/* platform.c overrides this with platform_feed_watchdog(); the weak default
 * keeps the host memory-map tool (storage sources only) linkable. */
__attribute__((weak)) void launchcore_template_feed_watchdog(void) {}

static const launchcore_stm32h7_flash_config_t internal_cfg = {
    .base = LAUNCHCORE_INTERNAL_FLASH_BASE,
    .size = LAUNCHCORE_INTERNAL_FLASH_SIZE,
    .sector_bytes = BOARD_INTERNAL_SECTOR_BYTES,
    .write_bytes = BOARD_INTERNAL_WRITE_BYTES,
    .writable = internal_writable,
    .writable_count = sizeof(internal_writable) / sizeof(internal_writable[0]),
    .executable = NULL,
    .executable_count = 0u,
    .layout = &layout,
    .feed_watchdog = NULL,
    .invalidate_dcache = launchcore_stm32h7_dcache_invalidate,
};

static const launchcore_hyperflash_storage_config_t external_cfg = {
    .base = BOARD_HYPERFLASH_BASE,
    .writable = external_writable,
    .writable_count = sizeof(external_writable) / sizeof(external_writable[0]),
    .executable = external_executable,
    .executable_count = sizeof(external_executable) / sizeof(external_executable[0]),
    .layout = &layout,
    .feed_watchdog = launchcore_template_feed_watchdog,
    .invalidate_dcache = launchcore_stm32h7_dcache_invalidate,
};

/*
 * TODO: replace with launchcore storage_route.
 * Minimal local dispatch composing the two backends by address range until
 * the generic routing storage driver lands.
 */
static const launchcore_storage_driver_t *route(uint32_t a)
{
    if (a >= LAUNCHCORE_INTERNAL_FLASH_BASE &&
        a - LAUNCHCORE_INTERNAL_FLASH_BASE < LAUNCHCORE_INTERNAL_FLASH_SIZE)
        return &launchcore_stm32h7_flash_storage_driver;
    if (a >= BOARD_HYPERFLASH_BASE && a - BOARD_HYPERFLASH_BASE < BOARD_HYPERFLASH_BYTES)
        return &launchcore_hyperflash_storage_driver;
    return NULL;
}

static launchcore_storage_status_t init(void)
{
    launchcore_stm32h7_flash_configure(&internal_cfg);
    if (!launchcore_hyperflash_storage_configure(&external_cfg)) return LAUNCHCORE_STORAGE_ERR_INIT;
    /* A missing HyperFlash must not stop the bootloader: its backend reports
     * LAUNCHCORE_STORAGE_ERR_INIT per access and recovery still runs. */
    return launchcore_stm32h7_flash_storage_driver.init();
}

static launchcore_storage_status_t erase(uint32_t a, uint32_t n)
{
    const launchcore_storage_driver_t *d = route(a);
    return d != NULL ? d->erase(a, n) : LAUNCHCORE_STORAGE_ERR_RANGE;
}

static launchcore_storage_status_t write_data(uint32_t a, const void *data, uint32_t n)
{
    const launchcore_storage_driver_t *d = route(a);
    return d != NULL ? d->write(a, data, n) : LAUNCHCORE_STORAGE_ERR_RANGE;
}

static launchcore_storage_status_t read_data(uint32_t a, void *data, uint32_t n)
{
    const launchcore_storage_driver_t *d = route(a);
    return d != NULL ? d->read(a, data, n) : LAUNCHCORE_STORAGE_ERR_RANGE;
}

static launchcore_storage_status_t mapped(void)
{
    return launchcore_hyperflash_storage_driver.enable_memory_mapped();
}

static bool executable(uint32_t a)
{
    return launchcore_hyperflash_storage_driver.is_executable_addr(a);
}

static const launchcore_storage_layout_t *get_layout(void)
{
    return &layout;
}

const launchcore_storage_driver_t launchcore_board_storage_driver = {
    .init = init,
    .erase = erase,
    .write = write_data,
    .read = read_data,
    .enable_memory_mapped = mapped,
    .is_executable_addr = executable,
    .layout = get_layout,
};
