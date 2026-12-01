#pragma once

/*
 * STM32 CRC-unit backend for launchcore_crc32_* (bootloader/src/crc32_stm32.c,
 * a drop-in replacement for crc32.c; link exactly one of the two).
 *
 * Every launchcore_crc32_update() call borrows the CRC unit for at most
 * LAUNCHCORE_CRC32_STM32_CHUNK bytes at a time between
 * launchcore_crc32_lock() and launchcore_crc32_unlock(). Inside that window
 * it saves the unit's whole state (data register, CR, INIT, POL and the clock
 * enable bit), computes, and restores it, so the unit looks untouched to
 * other users afterwards, including an application that keeps its own
 * configuration or is half way through HAL_CRC_Accumulate(). No state is held
 * between calls: streaming works by reloading the running CRC each time.
 *
 * The default lock masks interrupts (PRIMASK) and restores the caller's mask,
 * which makes each window atomic on a single core against threads and
 * interrupt handlers that use the CRC unit. Firmware that feeds the CRC unit
 * by DMA, or runs on a second core sharing it, must override both hooks to
 * exclude that user (or build its application with crc32.c).
 */

#include "launchcore/config.h"

#include <stdint.h>

/* Returns a token handed back to launchcore_crc32_unlock(). Weak; the default
 * returns PRIMASK and masks interrupts. */
uint32_t launchcore_crc32_lock(void);
/* Weak; the default restores PRIMASK from the token. */
void launchcore_crc32_unlock(uint32_t token);
