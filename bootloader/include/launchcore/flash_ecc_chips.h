#pragma once
/* Flash ECC registers of the chips whose double ECC error raises an NMI, for
 * launchcore/read_guard.h in the bootloader (bootloader/src/main.c), keyed on
 * the CMSIS part or family macro the bootloader target defines. A board that
 * sets LAUNCHCORE_FLASH_ECCR itself, or LAUNCHCORE_FLASH_ECC_AUTO 0, gets none
 * of this. The values are the first stage's (first_stage_chips.h), TrustZone
 * off (non-secure addresses), plus the flags of the areas a bootloader read
 * never touches (LAUNCHCORE_FLASH_ECC_FOREIGN): a double error there is not
 * the read's damage.
 *
 * STM32H7 is not here: a double error there is a bus fault, which the guard
 * handles with LAUNCHCORE_FLASH_TORN_BUS_FAULT 1 (the board opts in; the guard
 * masks interrupts with FAULTMASK while it reads). */

#if defined(STM32G4) || defined(STM32G431xx) || defined(STM32G441xx) || defined(STM32G471xx) || \
    defined(STM32G473xx) || defined(STM32G474xx) || defined(STM32G483xx) || defined(STM32G484xx) || \
    defined(STM32G491xx) || defined(STM32G4A1xx) || defined(STM32GBK1CB)
/* RM0440 3.7.7 FLASH_ECCR. */
#define LAUNCHCORE_FLASH_ECCR 0x40022018u
#define LAUNCHCORE_FLASH_ECC_FLAGS 0xF0000000u   /* ECCD, ECCC, ECCD2, ECCC2 */
#define LAUNCHCORE_FLASH_ACR 0x40022000u         /* data cache flushed before a guarded read */
#define LAUNCHCORE_FLASH_ECC_FOREIGN (1u << 22)  /* SYSF_ECC */

#elif defined(STM32U5) || defined(STM32U535xx) || defined(STM32U545xx) || defined(STM32U575xx) || \
    defined(STM32U585xx) || defined(STM32U595xx) || defined(STM32U599xx) || defined(STM32U5A5xx) || \
    defined(STM32U5A9xx) || defined(STM32U5F7xx) || defined(STM32U5F9xx) || defined(STM32U5G7xx) || \
    defined(STM32U5G9xx)
/* RM0456 7.9 FLASH_ECCR. */
#define LAUNCHCORE_FLASH_ECCR 0x40022030u
#define LAUNCHCORE_FLASH_ECC_FLAGS 0xC0000000u   /* ECCD, ECCC */
#define LAUNCHCORE_FLASH_ICACHE_CR 0x40030400u
#define LAUNCHCORE_FLASH_ECC_FOREIGN (1u << 22)  /* SYSF_ECC */

#elif defined(STM32L5) || defined(STM32L552xx) || defined(STM32L562xx)
/* RM0438 6.9.11 FLASH_ECCR. */
#define LAUNCHCORE_FLASH_ECCR 0x40022030u
#define LAUNCHCORE_FLASH_ECC_FLAGS 0xF0000000u   /* ECCD, ECCC, ECCD2, ECCC2 */
#define LAUNCHCORE_FLASH_ICACHE_CR 0x40030400u
#define LAUNCHCORE_FLASH_ECC_FOREIGN (1u << 22)  /* SYSF_ECC */

#elif defined(STM32H5) || defined(STM32H503xx) || defined(STM32H523xx) || defined(STM32H533xx) || \
    defined(STM32H562xx) || defined(STM32H563xx) || defined(STM32H573xx)
/* RM0481 7.11 FLASH_ECCCORR / FLASH_ECCDETR. */
#define LAUNCHCORE_FLASH_ECCR 0x40022104u        /* FLASH_ECCDETR */
#define LAUNCHCORE_FLASH_ECC_FLAGS 0x80000000u   /* ECCD */
#define LAUNCHCORE_FLASH_ECCC_REG 0x40022100u    /* FLASH_ECCCORR */
#define LAUNCHCORE_FLASH_ECCC_FLAG 0x40000000u   /* ECCC */
#define LAUNCHCORE_FLASH_ICACHE_CR 0x40030400u
/* OBK_ECC, DATA_ECC (high-cycle data area), SYSF_ECC, OTP_ECC */
#define LAUNCHCORE_FLASH_ECC_FOREIGN ((1u << 20) | (1u << 21) | (1u << 23) | (1u << 24))
#endif
