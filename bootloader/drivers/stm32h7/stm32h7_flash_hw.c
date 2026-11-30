/*
 * STM32H7 internal flash register operations (bank 1 only). These are the
 * register sequences HAL_FLASH_Unlock / HAL_FLASH_Lock / HAL_FLASHEx_Erase
 * (FLASH_TYPEERASE_SECTORS, FLASH_VOLTAGE_RANGE_3) / HAL_FLASH_Program
 * (FLASH_TYPEPROGRAM_FLASHWORD) perform on a single-bank part, which is what
 * H7-Prototype Bootloader/storage_board.c called. Needs the CMSIS device
 * header (e.g. -DSTM32H735xx with stm32h7xx.h on the include path).
 */
#include "launchcore/drivers/stm32h7_flash.h"

#include "stm32h7xx.h"

#include <string.h>

#ifndef LAUNCHCORE_STM32H7_FLASH_TIMEOUT_MS
#define LAUNCHCORE_STM32H7_FLASH_TIMEOUT_MS 50000u /* HAL FLASH_TIMEOUT_VALUE */
#endif

/* FLASH_FLAG_ALL_ERRORS_BANK1 */
#if defined(FLASH_SR_OPERR)
#define FLASH_ERRORS_BANK1                                                                \
    (FLASH_SR_WRPERR | FLASH_SR_PGSERR | FLASH_SR_STRBERR | FLASH_SR_INCERR |             \
     FLASH_SR_OPERR | FLASH_SR_RDPERR | FLASH_SR_RDSERR | FLASH_SR_SNECCERR |             \
     FLASH_SR_DBECCERR | FLASH_SR_CRCRDERR)
#else
#define FLASH_ERRORS_BANK1                                                                \
    (FLASH_SR_WRPERR | FLASH_SR_PGSERR | FLASH_SR_STRBERR | FLASH_SR_INCERR |             \
     FLASH_SR_RDPERR | FLASH_SR_RDSERR | FLASH_SR_SNECCERR | FLASH_SR_DBECCERR |          \
     FLASH_SR_CRCRDERR)
#endif

/* FLASH_WaitForLastOperation(FLASH_TIMEOUT_VALUE, FLASH_BANK_1). The time base
 * is the DWT cycle counter; when it is not running the wait is unbounded,
 * like the HAL with a stopped tick. */
static bool wait_last_operation(void)
{
    const uint64_t limit = (uint64_t)LAUNCHCORE_STM32H7_FLASH_TIMEOUT_MS * (SystemCoreClock / 1000u);
    uint64_t elapsed = 0u;
    uint32_t last = DWT->CYCCNT;
    while ((FLASH->SR1 & FLASH_SR_QW) != 0u) {
        const uint32_t now = DWT->CYCCNT;
        elapsed += (uint32_t)(now - last);
        last = now;
        if (limit != 0u && elapsed > limit) return false;
    }
    const uint32_t errors = FLASH->SR1 & FLASH_ERRORS_BANK1;
    if (errors != 0u) {
        FLASH->CCR1 = errors;
        return false;
    }
    if ((FLASH->SR1 & FLASH_SR_EOP) != 0u) FLASH->CCR1 = FLASH_SR_EOP;
    return true;
}

bool launchcore_stm32h7_flash_hw_unlock(void)
{
    if ((FLASH->CR1 & FLASH_CR_LOCK) != 0u) {
        FLASH->KEYR1 = 0x45670123u; /* FLASH_KEY1 */
        FLASH->KEYR1 = 0xCDEF89ABu; /* FLASH_KEY2 */
        if ((FLASH->CR1 & FLASH_CR_LOCK) != 0u) return false;
    }
    return true;
}

void launchcore_stm32h7_flash_hw_lock(void)
{
    FLASH->CR1 |= FLASH_CR_LOCK;
}

bool launchcore_stm32h7_flash_hw_erase_sector(uint32_t sector)
{
    if (!wait_last_operation()) return false;
#if defined(FLASH_CR_PSIZE)
    FLASH->CR1 &= ~(FLASH_CR_PSIZE | FLASH_CR_SNB);
    FLASH->CR1 |= FLASH_CR_SER | FLASH_CR_PSIZE_1 /* FLASH_VOLTAGE_RANGE_3 */ |
                  (sector << FLASH_CR_SNB_Pos) | FLASH_CR_START;
#else
    FLASH->CR1 &= ~FLASH_CR_SNB;
    FLASH->CR1 |= FLASH_CR_SER | (sector << FLASH_CR_SNB_Pos) | FLASH_CR_START;
#endif
    const bool ok = wait_last_operation();
    FLASH->CR1 &= ~(FLASH_CR_SER | FLASH_CR_SNB);
    return ok;
}

bool launchcore_stm32h7_flash_hw_program_word(uint32_t addr, const uint32_t *words, uint32_t nwords)
{
    volatile uint32_t *dst = (volatile uint32_t *)addr;
    if (nwords == 0u || !wait_last_operation()) return false;
    FLASH->CR1 |= FLASH_CR_PG;
    __ISB();
    __DSB();
    for (uint32_t i = 0; i < nwords; ++i) dst[i] = words[i];
    __ISB();
    __DSB();
    const bool ok = wait_last_operation();
    FLASH->CR1 &= ~FLASH_CR_PG;
    return ok;
}

void launchcore_stm32h7_flash_hw_read(uint32_t addr, void *data, uint32_t len)
{
    memcpy(data, (const void *)(uintptr_t)addr, len);
}

void launchcore_stm32h7_dcache_invalidate(uint32_t addr, uint32_t len)
{
#if defined(__DCACHE_PRESENT) && (__DCACHE_PRESENT == 1U)
    if ((SCB->CCR & SCB_CCR_DC_Msk) != 0u) {
        const uint32_t start = addr & ~31u;
        const uint32_t end = (addr + len + 31u) & ~31u;
        SCB_InvalidateDCache_by_Addr((void *)start, (int32_t)(end - start));
    }
#else
    (void)addr;
    (void)len;
#endif
}
