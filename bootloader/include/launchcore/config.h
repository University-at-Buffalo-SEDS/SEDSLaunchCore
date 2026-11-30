#pragma once

/*
 * Build-time configuration. Every macro here may be overridden by the board,
 * either with a compiler definition (-DLAUNCHCORE_BOOTLOADER_VERSION=7u) or by
 * defining LAUNCHCORE_CONFIG_FILE to a header that is included first, e.g.
 * -DLAUNCHCORE_CONFIG_FILE='"board_launchcore_config.h"'. Do not shadow this
 * header on the include path; new options are added here with defaults.
 * docs/porting_guide.md lists the overridable macros.
 */
#ifdef LAUNCHCORE_CONFIG_FILE
#include LAUNCHCORE_CONFIG_FILE
#endif

/* Version of this bootloader build. Bundles carrying a newer bootloader
 * version are installed; boards must raise it with every bootloader release. */
#ifndef LAUNCHCORE_BOOTLOADER_VERSION
#define LAUNCHCORE_BOOTLOADER_VERSION 1u
#endif

/* Boot attempts a pending image gets before it is rejected. */
#ifndef LAUNCHCORE_DEFAULT_MAX_BOOT_ATTEMPTS
#define LAUNCHCORE_DEFAULT_MAX_BOOT_ATTEMPTS 3u
#endif

/* Storage routing driver (storage_route.c, opt-in): erase sectors tracked by
 * all LAUNCHCORE_STORAGE_ROUTE_LAZY_ERASE routes together. Costs two bits of
 * RAM per sector, only in builds that compile storage_route.c. The default
 * covers 64 MiB of 256 KiB sectors. */
#ifndef LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS
#define LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS 256u
#endif

/* --- Optional STM32 HAL SHA-256 backend (bootloader/src/sha256_stm32_hal.c).
 * Unused by the default software backend. */

/* Timeout passed to the HAL calls that wait for the HASH peripheral. */
#ifndef LAUNCHCORE_SHA256_STM32_HAL_TIMEOUT_MS
#define LAUNCHCORE_SHA256_STM32_HAL_TIMEOUT_MS 1000u
#endif

/* 1: the default launchcore_sha256_lock/unlock forward to the H7-Prototype
 * hook names board_sha256_lock/unlock, so firmware that overrides those keeps
 * working unchanged. */
#ifndef LAUNCHCORE_SHA256_BOARD_LOCK_COMPAT
#define LAUNCHCORE_SHA256_BOARD_LOCK_COMPAT 0
#endif

/* --- Optional HMAC-SHA256 bootloader signature (bootloader/src/
 * bootloader_signature_hmac.c). 0 keeps platform_verify_bootloader_signature
 * fail-closed unless the board defines it. 1 makes that file define it as
 * HMAC-SHA256(key, SHA-256(bootloader image)) with the key returned by the
 * board's launchcore_bootloader_signing_key(). */
#ifndef LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC
#define LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC 0
#endif

/* Bootloader-to-application boot-info block (docs/boot_info.md). When 1, the
 * bootloader writes launchcore_boot_info_t just before the jump; compile
 * bootloader/src/boot_info.c and reserve the block in both linker scripts. */
#ifndef LAUNCHCORE_BOOT_INFO_ENABLE
#define LAUNCHCORE_BOOT_INFO_ENABLE 0
#endif

/* When 1, the bootloader calls platform_boot_info_fill() so the board can add
 * external-memory status and board-specific data before the block is sealed. */
#ifndef LAUNCHCORE_BOOT_INFO_PLATFORM_HOOK
#define LAUNCHCORE_BOOT_INFO_PLATFORM_HOOK 0
#endif

/* Bytes reserved for the block (the linker generators' BOOT_INFO_SIZE). Its
 * location is the linker symbol __launchcore_boot_info_start unless the board
 * defines LAUNCHCORE_BOOT_INFO_ADDR (e.g. 0x20000000u for H7 DTCM). */
#ifndef LAUNCHCORE_BOOT_INFO_REGION_SIZE
#define LAUNCHCORE_BOOT_INFO_REGION_SIZE 128u
#endif
