#pragma once

/*
 * Optional STM32 HASH-peripheral backend for the launchcore_sha256_* API
 * (bootloader/src/sha256_stm32_hal.c, a drop-in replacement for sha256.c).
 *
 * The chip has one HASH peripheral and the backend keeps its HAL handle in a
 * static, so only one digest can be in progress at a time. The backend calls
 * launchcore_sha256_lock() at the start of launchcore_sha256_init() and
 * launchcore_sha256_unlock() at the end of launchcore_sha256_final(), on every
 * path, including when the HAL fails. Both are weak no-ops; a multi-threaded
 * firmware overrides them with a mutex. Every init must be followed by exactly
 * one final on the same thread, and digests must not be nested (a second init
 * before the first final deadlocks a non-recursive mutex and corrupts the
 * first digest with a recursive one).
 */

#include "launchcore/config.h"

void launchcore_sha256_lock(void);
void launchcore_sha256_unlock(void);

#if LAUNCHCORE_SHA256_BOARD_LOCK_COMPAT
/* Hook names of the H7-Prototype board copy of this backend. With
 * LAUNCHCORE_SHA256_BOARD_LOCK_COMPAT=1 the default launchcore_sha256_lock()
 * and launchcore_sha256_unlock() forward to these (weak no-ops unless the
 * firmware defines them). */
void board_sha256_lock(void);
void board_sha256_unlock(void);
#endif
