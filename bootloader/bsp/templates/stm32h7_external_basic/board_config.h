#pragma once
/*
 * STM32H7 + HyperBus template, defaults from the hardware-tested H7 Prototype
 * (STM32H735IGK6 + S26HL512T HyperFlash + IS66WVH64M8 HyperRAM).
 *
 * Literal values only: CMake's linker generation (LAYOUT_PREFIX BOARD)
 * parses these with simple regexes.
 *
 * Internal flash (1 MiB, single bank, 8 x 128 KiB sectors, 32-byte flash word):
 *   0x08000000  bootloader                128 KiB  sector 0
 *   0x08020000  LaunchCore metadata copy 0 128 KiB  sector 1
 *   0x08040000  LaunchCore metadata copy 1 128 KiB  sector 2
 *   0x08060000  persistent store          256 KiB  sectors 3-4
 *   0x080A0000  bootloader update staging 128 KiB  sector 5
 *   0x080C0000  provisioning record       128 KiB  sector 6 (device secrets)
 *   0x080E0000  reserved                  128 KiB  sector 7
 *
 * HyperFlash (64 MiB, memory mapped at 0x90000000 by OCTOSPI1, 256 KiB sectors):
 *   0x90000000  guard (never written)
 *   0x90040000  slot A  16 MiB  (vector table at +0x400)
 *   0x91040000  slot B  16 MiB  (vector table at +0x400)
 *   0x92040000  free
 *
 * The Cortex-M7 vector table is aligned to its size rounded up to a power of
 * two; with more than 128 vectors (the H735 has 163) that is 1 KiB, so the
 * image header area is 0x400.
 */
#define LAUNCHCORE_STM32_FAMILY "STM32H7"
#define LAUNCHCORE_INTERNAL_FLASH_BASE 0x08000000u
#define LAUNCHCORE_INTERNAL_FLASH_SIZE 0x00100000u
#define LAUNCHCORE_INTERNAL_SRAM_BASE 0x24000000u
#define LAUNCHCORE_INTERNAL_SRAM_SIZE 0x00050000u
#define LAUNCHCORE_BOOTLOADER_SIZE 0x00020000u
#define LAUNCHCORE_EXTERNAL_FLASH_BASE 0x90000000u
#define LAUNCHCORE_EXTERNAL_FLASH_SIZE 0x04000000u
#define LAUNCHCORE_EXTERNAL_RAM_BASE 0x70000000u
#define LAUNCHCORE_EXTERNAL_RAM_SIZE 0x04000000u

/* Internal flash geometry (128 KiB sectors, 256-bit flash word). */
#define BOARD_INTERNAL_SECTOR_BYTES 0x00020000u
#define BOARD_INTERNAL_WRITE_BYTES 32u

#define BOARD_METADATA0_BASE 0x08020000u
#define BOARD_METADATA1_BASE 0x08040000u
#define BOARD_METADATA_BYTES 0x00020000u
#define BOARD_PERSIST_BASE 0x08060000u
#define BOARD_PERSIST_SIZE 0x00040000u
#define BOARD_BOOTLOADER_STAGING_BASE 0x080A0000u
#define BOARD_BOOTLOADER_STAGING_SIZE 0x00020000u
/* With LAUNCHCORE_BOOTLOADER_COPIES: the staging sector is copy A, and
 * LAUNCHCORE_BOOTLOADER_SIZE at 0x08000000 is the first stage. */
#define BOARD_BOOTLOADER_COPY_A_BASE 0x080A0000u
#define BOARD_BOOTLOADER_COPY_B_BASE 0x080E0000u
/* Provisioning record (launchcore/provision.h): internal flash, so an RDP
 * regression erases it. Never writable by the application. */
#define BOARD_PROVISION_BASE 0x080C0000u
#define BOARD_PROVISION_SIZE 0x00020000u

/* HyperFlash geometry (S26HL512T). */
#define BOARD_HYPERFLASH_BASE 0x90000000u
#define BOARD_HYPERFLASH_BYTES 0x04000000u
#define BOARD_HYPERFLASH_SECTOR_BYTES 0x00040000u
#define BOARD_HYPERFLASH_PAGE_BYTES 512u
#define BOARD_HYPERFLASH_ECC_UNIT_BYTES 16u

#define BOARD_SLOT_A_BASE 0x90040000u
#define BOARD_SLOT_A_SIZE 0x01000000u
#define BOARD_SLOT_B_BASE 0x91040000u
#define BOARD_SLOT_B_SIZE 0x01000000u
#define BOARD_IMAGE_HEADER_BYTES 0x00000400u
#define BOARD_VECTOR_TABLE 0x90040400u
#define BOARD_SLOT_B_VECTOR_TABLE 0x91040400u

/* HyperRAM (IS66WVH64M8, memory mapped at 0x70000000 by OCTOSPI2). */
#define BOARD_HYPERRAM_BASE 0x70000000u
#define BOARD_HYPERRAM_BYTES 0x04000000u

/* RAM an application's initial stack pointer may point into. */
#define BOARD_DTCM_BASE 0x20000000u
#define BOARD_DTCM_SIZE 0x00020000u
