#pragma once
/* test_boot_ecc.c: the flash ECC registers (addresses from
 * launchcore/flash_ecc_chips.h for the part macro the test is built with) are
 * modelled by the test. */
#include <stdint.h>
void test_flash_reg_write(uint32_t address, uint32_t value);
uint32_t test_flash_reg_read(uint32_t address);
#define LAUNCHCORE_FLASH_REG_WRITE(addr, value) test_flash_reg_write((addr), (value))
#define LAUNCHCORE_FLASH_REG_READ(addr) test_flash_reg_read(addr)
