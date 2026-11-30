#pragma once
/*
 * Blocking HyperFlash storage backend for the bootloader (runs from internal
 * flash), built on launchcore/drivers/hyperbus.h. Upstreamed from
 * H7-Prototype Bootloader/hyperflash_boot.c + the external_* half of
 * storage_board.c.
 *
 * This is a plain launchcore_storage_driver_t over absolute (memory-mapped)
 * addresses. It has no lazy erase and no routing: compose it with the
 * internal-flash backend through the routing storage driver, which owns the
 * layout and the region dispatch.
 *
 *   erase  whole sectors, each erased and polled (watchdog fed around it)
 *   write  ECC-unit aligned start; split at page boundaries; a tail that is
 *          not a whole ECC unit is padded with 0xFF (so that unit cannot be
 *          programmed again before an erase); verified via the mapped window
 *   read   memory-mapped (enters mmap if needed)
 */
#include "launchcore/drivers/region.h"
#include "launchcore/storage.h"

#ifndef LAUNCHCORE_HYPERFLASH_MAX_PAGE_BYTES
#define LAUNCHCORE_HYPERFLASH_MAX_PAGE_BYTES 512u
#endif

typedef struct {
    uint32_t base;                          /* memory-mapped base, e.g. 0x90000000 */
    const launchcore_region_t *writable;    /* absolute ranges erase/write may touch */
    uint32_t writable_count;
    const launchcore_region_t *executable;  /* absolute ranges code may run from */
    uint32_t executable_count;
    const launchcore_storage_layout_t *layout; /* returned by .layout (may be NULL) */
    void (*feed_watchdog)(void);            /* optional, around each sector erase */
    void (*invalidate_dcache)(uint32_t addr, uint32_t len); /* optional */
} launchcore_hyperflash_storage_config_t;

/* Stores the pointer; cfg must stay valid. Geometry comes from g_hb_flash
 * (hb_flash_probe). Returns false if the probed page exceeds
 * LAUNCHCORE_HYPERFLASH_MAX_PAGE_BYTES. */
bool launchcore_hyperflash_storage_configure(const launchcore_hyperflash_storage_config_t *cfg);

extern const launchcore_storage_driver_t launchcore_hyperflash_storage_driver;
