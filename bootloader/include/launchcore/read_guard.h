#pragma once
/* A power loss while programming can leave flash words that fail their ECC.
 * Between begin and end, reading such a word is only remembered; end returns
 * false if it happened.
 *
 * How a torn word shows up depends on the chip, and a firmware build with two
 * bootloader copies must say which (config.h checks):
 *  - STM32H7: a bus fault. LAUNCHCORE_FLASH_TORN_BUS_FAULT 1. The guard
 *    ignores bus faults (BFHFNMIGN) and looks at the fault status afterwards.
 *  - STM32G4, H5, U5, L5: a double ECC error raises an NMI, and the read may
 *    even give the stored data. The board sets
 *      LAUNCHCORE_FLASH_ECCR        the register with ECCD (G4/U5/L5 FLASH_ECCR,
 *                                   H5 FLASH_ECCDETR)
 *      LAUNCHCORE_FLASH_ECC_FLAGS   its write-1-to-clear flags (ECCD, ECCC, and
 *                                   ECCD2/ECCC2 where the part has them)
 *      LAUNCHCORE_FLASH_ECCC_REG    H5 only: FLASH_ECCCORR, and
 *      LAUNCHCORE_FLASH_ECCC_FLAG   its ECCC bit
 *      LAUNCHCORE_FLASH_ACR         G4 only: FLASH_ACR, whose data cache is
 *                                   flushed so that nothing read before the
 *                                   guard answers from the cache
 *      LAUNCHCORE_FLASH_ICACHE_CR   U5/H5 with the ICACHE on: ICACHE_CR, whose
 *                                   CACHEINV is set (the NMI handler must do it)
 *    and its NMI_Handler calls launchcore_flash_ecc_nmi() in the bootloader
 *    and in the application, besides its own NMI work (clock security etc.).
 *    The guard clears the flags first, because a left-over single-error flag
 *    stops the next double error from being flagged (RM0456 7.3.2), then
 *    counts the NMIs and also looks at ECCD itself. */
#include "launchcore/config.h"
#include <stdbool.h>
#include <stdint.h>

#if defined(LAUNCHCORE_FLASH_ECCR)
#ifndef LAUNCHCORE_FLASH_ECC_FLAGS
#error "LAUNCHCORE_FLASH_ECCR needs LAUNCHCORE_FLASH_ECC_FLAGS (the ECCD/ECCC bits to clear)"
#endif
/* ECCD (bit 31) and ECCD2 (bit 29) among the flags. */
#define LAUNCHCORE_FLASH_ECCD_MASK ((uint32_t)(LAUNCHCORE_FLASH_ECC_FLAGS) & 0xA0000000u)

/* Register access; host tests replace them to model the flash. */
#ifndef LAUNCHCORE_FLASH_REG_WRITE
#if LAUNCHCORE_TARGET_CORTEX_M
#define LAUNCHCORE_FLASH_REG_WRITE(addr, value) (*(volatile uint32_t *)(uintptr_t)(addr) = (value))
#define LAUNCHCORE_FLASH_REG_READ(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
#else
#define LAUNCHCORE_FLASH_REG_WRITE(addr, value) ((void)(addr), (void)(value))
#define LAUNCHCORE_FLASH_REG_READ(addr) ((void)(addr), 0u)
#endif
#endif

/* Double ECC errors seen so far. Weak, so that every file including this
 * header shares the one counter without a source file of its own. */
__attribute__((weak)) volatile uint32_t launchcore_flash_ecc_errors;

static inline void launchcore_flash_ecc_clear(void)
{
    LAUNCHCORE_FLASH_REG_WRITE(LAUNCHCORE_FLASH_ECCR, LAUNCHCORE_FLASH_ECC_FLAGS);
#ifdef LAUNCHCORE_FLASH_ECCC_REG
    LAUNCHCORE_FLASH_REG_WRITE(LAUNCHCORE_FLASH_ECCC_REG, LAUNCHCORE_FLASH_ECCC_FLAG);
#endif
}

static inline void launchcore_flash_icache_invalidate(void)
{
#ifdef LAUNCHCORE_FLASH_ICACHE_CR
    LAUNCHCORE_FLASH_REG_WRITE(LAUNCHCORE_FLASH_ICACHE_CR,
                               LAUNCHCORE_FLASH_REG_READ(LAUNCHCORE_FLASH_ICACHE_CR) | 0x2u); /* CACHEINV */
#endif
}

/* From NMI_Handler: clears the flash ECC flags (so the NMI ends) and counts. */
static inline void launchcore_flash_ecc_nmi(void)
{
    if ((LAUNCHCORE_FLASH_REG_READ(LAUNCHCORE_FLASH_ECCR) & LAUNCHCORE_FLASH_ECCD_MASK) != 0u)
        launchcore_flash_ecc_errors = launchcore_flash_ecc_errors + 1u;
    launchcore_flash_ecc_clear();
    launchcore_flash_icache_invalidate();
}

static inline uint32_t launchcore_read_guard_begin(void)
{
#ifdef LAUNCHCORE_FLASH_ACR
    /* G4: flush the flash data cache (DCEN off, DCRST pulse, DCEN as it was). */
    const uint32_t acr = LAUNCHCORE_FLASH_REG_READ(LAUNCHCORE_FLASH_ACR);
    LAUNCHCORE_FLASH_REG_WRITE(LAUNCHCORE_FLASH_ACR, acr & ~(1u << 10));
    LAUNCHCORE_FLASH_REG_WRITE(LAUNCHCORE_FLASH_ACR, (acr & ~(1u << 10)) | (1u << 12));
    LAUNCHCORE_FLASH_REG_WRITE(LAUNCHCORE_FLASH_ACR, acr & ~(1u << 12));
#endif
    launchcore_flash_icache_invalidate();
    launchcore_flash_ecc_clear();
#if LAUNCHCORE_TARGET_CORTEX_M
    __asm volatile("dsb 0xF\n\tisb 0xF" ::: "memory");
#endif
    return launchcore_flash_ecc_errors;
}

static inline bool launchcore_read_guard_end(uint32_t before)
{
#if LAUNCHCORE_TARGET_CORTEX_M
    __asm volatile("dsb 0xF\n\tisb 0xF" ::: "memory");
#endif
    /* The NMI may not be taken yet: ECCD itself says so too. */
    const bool flagged = (LAUNCHCORE_FLASH_REG_READ(LAUNCHCORE_FLASH_ECCR) & LAUNCHCORE_FLASH_ECCD_MASK) != 0u;
    if (flagged) launchcore_flash_ecc_clear();
    return !flagged && launchcore_flash_ecc_errors == before;
}

#elif LAUNCHCORE_TARGET_CORTEX_M
#define LAUNCHCORE_GUARD_CCR (*(volatile uint32_t *)0xE000ED14u)
#define LAUNCHCORE_GUARD_CFSR (*(volatile uint32_t *)0xE000ED28u)
#define LAUNCHCORE_GUARD_BFHFNMIGN (1u << 8)
#define LAUNCHCORE_GUARD_BUS_FAULTS 0x0000FF00u

static inline uint32_t launchcore_read_guard_begin(void)
{
    uint32_t mask;
    __asm volatile("mrs %0, faultmask\n\tcpsid f" : "=r"(mask)::"memory");
    LAUNCHCORE_GUARD_CFSR = LAUNCHCORE_GUARD_BUS_FAULTS;
    LAUNCHCORE_GUARD_CCR |= LAUNCHCORE_GUARD_BFHFNMIGN;
    __asm volatile("dsb 0xF\n\tisb 0xF" ::: "memory");
    return mask;
}

static inline bool launchcore_read_guard_end(uint32_t mask)
{
    __asm volatile("dsb 0xF\n\tisb 0xF" ::: "memory");
    const bool ok = (LAUNCHCORE_GUARD_CFSR & LAUNCHCORE_GUARD_BUS_FAULTS) == 0u;
    LAUNCHCORE_GUARD_CFSR = LAUNCHCORE_GUARD_BUS_FAULTS;
    LAUNCHCORE_GUARD_CCR &= ~LAUNCHCORE_GUARD_BFHFNMIGN;
    __asm volatile("dsb 0xF\n\tisb 0xF\n\tmsr faultmask, %0" ::"r"(mask) : "memory");
    return ok;
}
#else
static inline uint32_t launchcore_read_guard_begin(void) { return 0u; }
static inline bool launchcore_read_guard_end(uint32_t mask) { (void)mask; return true; }
#endif
