/*
 * Internal-flash register ops for builds without the STM32H7 device headers
 * (host builds of the stm32h7_external_basic template): every program/erase
 * fails, reads return erased flash.
 */
#include "launchcore/drivers/stm32h7_flash.h"

#include <string.h>

bool launchcore_stm32h7_flash_hw_unlock(void) { return false; }
void launchcore_stm32h7_flash_hw_lock(void) {}
bool launchcore_stm32h7_flash_hw_erase_sector(uint32_t sector) { (void)sector; return false; }

bool launchcore_stm32h7_flash_hw_program_word(uint32_t addr, const uint32_t *words, uint32_t nwords)
{
    (void)addr;
    (void)words;
    (void)nwords;
    return false;
}

void launchcore_stm32h7_flash_hw_read(uint32_t addr, void *data, uint32_t len)
{
    (void)addr;
    memset(data, 0xFF, len);
}

void launchcore_stm32h7_dcache_invalidate(uint32_t addr, uint32_t len)
{
    (void)addr;
    (void)len;
}
