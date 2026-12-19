#pragma once
/* test_bootloader_copies.c: the version is a variable, so that one program can
 * play the old and the new bootloader. The flash ECC registers are modelled by
 * the test (test_flash_reg_*). */
#include <stdint.h>
#include "first_stage_chips.h"
extern uint32_t test_bootloader_version;
#define LAUNCHCORE_BOOTLOADER_VERSION test_bootloader_version
#define LAUNCHCORE_BOOTLOADER_COPIES 1
#define LAUNCHCORE_BOOT_INFO_ENABLE 1
#define LAUNCHCORE_FIRST_STAGE_HANDOFF_HOST test_handoff
#define LAUNCHCORE_BOOTLOADER_RAM_BASE 0x24000000u
#if FS_TORN_NMI
#define LAUNCHCORE_FLASH_ECCR FS_ECCR
#define LAUNCHCORE_FLASH_ECC_FLAGS FS_ECC_FLAGS
#ifdef FS_ECCC_AT
#define LAUNCHCORE_FLASH_ECCC_REG FS_ECCC_AT
#define LAUNCHCORE_FLASH_ECCC_FLAG FS_ECCC_FLAG
#endif
void test_flash_reg_write(uint32_t address, uint32_t value);
uint32_t test_flash_reg_read(uint32_t address);
#define LAUNCHCORE_FLASH_REG_WRITE(addr, value) test_flash_reg_write((addr), (value))
#define LAUNCHCORE_FLASH_REG_READ(addr) test_flash_reg_read(addr)
#else
#define LAUNCHCORE_FLASH_TORN_BUS_FAULT 1
#endif
