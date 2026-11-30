#pragma once
/*
 * STM32H7 internal flash storage backend (single bank, 256-bit flash word,
 * 128 KiB sectors on the STM32H72x/73x), upstreamed from H7-Prototype
 * Bootloader/storage_board.c (internal_erase / internal_write / read) with
 * the HAL_FLASH* calls replaced by the identical register sequences.
 *
 *   bootloader/drivers/stm32h7/stm32h7_flash_storage.c  driver logic (portable)
 *   bootloader/drivers/stm32h7/stm32h7_flash_hw.c       register ops (ARM only)
 *
 * A plain launchcore_storage_driver_t over absolute addresses: no routing, no
 * lazy erase. Erase/write are refused outside cfg->writable (so the running
 * bootloader sector is protected unless a board lists it).
 */
#include "launchcore/drivers/region.h"
#include "launchcore/storage.h"

#define LAUNCHCORE_STM32H7_FLASH_WORD_BYTES 32u
#define LAUNCHCORE_STM32H7_FLASH_SECTOR_BYTES 0x00020000u

typedef struct {
    uint32_t base;                          /* 0x08000000 */
    uint32_t size;                          /* bank size, e.g. 0x00100000 */
    uint32_t sector_bytes;                  /* 0x00020000 */
    uint32_t write_bytes;                   /* flash word: 32 (H72x/73x/74x), 16 (H7A3/B) */
    const launchcore_region_t *writable;    /* absolute ranges erase/write may touch */
    uint32_t writable_count;
    const launchcore_region_t *executable;  /* optional */
    uint32_t executable_count;
    const launchcore_storage_layout_t *layout; /* returned by .layout (may be NULL) */
    void (*feed_watchdog)(void);            /* optional, between sectors */
    void (*invalidate_dcache)(uint32_t addr, uint32_t len); /* optional */
} launchcore_stm32h7_flash_config_t;

/* H7 Prototype defaults: 1 MiB bank, 128 KiB sectors, 32-byte flash word. */
#define LAUNCHCORE_STM32H7_FLASH_GEOMETRY_H735                                         \
    .base = 0x08000000u, .size = 0x00100000u,                                          \
    .sector_bytes = LAUNCHCORE_STM32H7_FLASH_SECTOR_BYTES,                             \
    .write_bytes = LAUNCHCORE_STM32H7_FLASH_WORD_BYTES

void launchcore_stm32h7_flash_configure(const launchcore_stm32h7_flash_config_t *cfg);
extern const launchcore_storage_driver_t launchcore_stm32h7_flash_storage_driver;

/* ---- pure helpers (host tested) */

/* Erase request -> first sector index and count; false if not whole sectors
 * inside a writable range. */
bool launchcore_stm32h7_flash_erase_plan(const launchcore_stm32h7_flash_config_t *cfg,
                                         uint32_t addr, uint32_t len, uint32_t *first_sector,
                                         uint32_t *sector_count);
/* Write request: flash-word aligned start, non-empty, writable. */
bool launchcore_stm32h7_flash_write_ok(const launchcore_stm32h7_flash_config_t *cfg,
                                       uint32_t addr, uint32_t len);
/* Fill one flash word from src (the tail padded with 0xFF); returns bytes taken. */
uint32_t launchcore_stm32h7_flash_fill_word(uint32_t word[LAUNCHCORE_STM32H7_FLASH_WORD_BYTES / 4u],
                                            uint32_t write_bytes, const uint8_t *src,
                                            uint32_t remaining);

/* ---- register ops (stm32h7_flash_hw.c; a host test fakes them) */
bool launchcore_stm32h7_flash_hw_unlock(void);
void launchcore_stm32h7_flash_hw_lock(void);
bool launchcore_stm32h7_flash_hw_erase_sector(uint32_t sector);
/* Program one flash word of nwords 32-bit words (8 on the H72x/73x). */
bool launchcore_stm32h7_flash_hw_program_word(uint32_t addr, const uint32_t *words, uint32_t nwords);
void launchcore_stm32h7_flash_hw_read(uint32_t addr, void *data, uint32_t len);
/* D-cache invalidate by address when the D-cache is enabled (both backends). */
void launchcore_stm32h7_dcache_invalidate(uint32_t addr, uint32_t len);
