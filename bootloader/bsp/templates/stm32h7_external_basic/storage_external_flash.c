/*
 * Storage for the STM32H7 HyperBus template:
 *   internal flash  metadata x2, persistent store, bootloader staging,
 *                   provisioning record
 *                   (launchcore_stm32h7_flash_storage_driver)
 *   HyperFlash      slot A, slot B, execute in place
 *                   (launchcore_hyperflash_storage_driver)
 */
#include "board_config.h"
#include "launchcore/config.h"
#include "launchcore/drivers/hyperbus.h"
#include "launchcore/drivers/hyperflash_storage.h"
#include "launchcore/drivers/stm32h7_flash.h"
#include "launchcore/storage.h"
#include "launchcore/storage_route.h"

#include <stddef.h>
#if LAUNCHCORE_BOOTLOADER_COPIES
#include "launchcore/bootloader_copies.h"
#define SET_AT_START /* init() fills in which copy is the staging area */
#else
#define SET_AT_START const
#endif

static SET_AT_START launchcore_storage_layout_t layout = {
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
    .provision_base = BOARD_PROVISION_BASE,
    .provision_size = BOARD_PROVISION_SIZE,
};

/* Internal flash: the bootloader sector is not writable through storage
 * (the self-update rewrites it from RAM). */
static SET_AT_START launchcore_region_t internal_writable[] = {
    {BOARD_BOOTLOADER_STAGING_BASE, BOARD_BOOTLOADER_STAGING_SIZE}, /* first: init() moves it */
    {BOARD_METADATA0_BASE, BOARD_METADATA_BYTES},
    {BOARD_METADATA1_BASE, BOARD_METADATA_BYTES},
    {BOARD_PERSIST_BASE, BOARD_PERSIST_SIZE},
    /* Bootloader only: an application build of this table must leave the
     * provisioning record out of its writable windows. */
    {BOARD_PROVISION_BASE, BOARD_PROVISION_SIZE},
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
 * The generic routing driver composes the two backends by address. HyperFlash
 * slots use lazy erase: update_begin()/recovery install only arm the 16 MiB
 * slot and each 256 KiB sector is erased right before its first write in the
 * session (about 50 s of up-front erase otherwise). Internal flash refuses a
 * second program of a 32-byte flash word.
 */
static const launchcore_storage_route_t routes[] = {
    {
        .base = LAUNCHCORE_INTERNAL_FLASH_BASE,
        .size = LAUNCHCORE_INTERNAL_FLASH_SIZE,
        .driver = &launchcore_stm32h7_flash_storage_driver,
        .geometry = {BOARD_INTERNAL_SECTOR_BYTES, BOARD_INTERNAL_WRITE_BYTES},
        .flags = LAUNCHCORE_STORAGE_ROUTE_NO_REPROGRAM | LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT,
    },
    {
        .base = BOARD_HYPERFLASH_BASE,
        .size = BOARD_HYPERFLASH_BYTES,
        .driver = &launchcore_hyperflash_storage_driver,
        .geometry = {BOARD_HYPERFLASH_SECTOR_BYTES, BOARD_HYPERFLASH_ECC_UNIT_BYTES},
        .flags = LAUNCHCORE_STORAGE_ROUTE_LAZY_ERASE | LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT |
                 LAUNCHCORE_STORAGE_ROUTE_MEMORY_MAPPED,
    },
};

static const launchcore_storage_route_table_t route_table = {
    .layout = &layout,
    .routes = routes,
    .route_count = sizeof(routes) / sizeof(routes[0]),
};

static launchcore_storage_status_t init(void)
{
    static bool configured;
    if (!configured) {
#if LAUNCHCORE_BOOTLOADER_COPIES
        launchcore_bootloader_copies_layout(&layout, BOARD_BOOTLOADER_COPY_A_BASE, BOARD_BOOTLOADER_COPY_B_BASE,
            BOARD_BOOTLOADER_STAGING_SIZE, launchcore_bootloader_copies_started().running);
        internal_writable[0].base = layout.bootloader_staging_base;
        internal_writable[0].size = layout.bootloader_staging_size;
#endif
        launchcore_stm32h7_flash_configure(&internal_cfg);
        if (!launchcore_hyperflash_storage_configure(&external_cfg)) return LAUNCHCORE_STORAGE_ERR_INIT;
        if (launchcore_storage_route_configure(&route_table) != LAUNCHCORE_STORAGE_OK) {
            return LAUNCHCORE_STORAGE_ERR_INIT;
        }
        configured = true;
    }
    /* A missing HyperFlash must not stop the bootloader: its backend reports
     * LAUNCHCORE_STORAGE_ERR_INIT per access and recovery still runs. */
    return launchcore_storage_route_driver.init();
}

static launchcore_storage_status_t erase(uint32_t a, uint32_t n) { return launchcore_storage_route_driver.erase(a, n); }
static launchcore_storage_status_t write_data(uint32_t a, const void *data, uint32_t n)
{
    return launchcore_storage_route_driver.write(a, data, n);
}
static launchcore_storage_status_t read_data(uint32_t a, void *data, uint32_t n)
{
    return launchcore_storage_route_driver.read(a, data, n);
}
static launchcore_storage_status_t mapped(void) { return launchcore_storage_route_driver.enable_memory_mapped(); }
static bool executable(uint32_t a) { return launchcore_storage_route_driver.is_executable_addr(a); }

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
