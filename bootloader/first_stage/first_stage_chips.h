#pragma once
/*
 * What the first stage needs to know about a chip family. One of
 * FIRST_STAGE_CHIP_<family> is defined by launchcore_add_first_stage(CHIP ...).
 *
 *   FS_IWDG_KR, FS_IWDG_PR  the independent watchdog the trial start runs
 *   FS_TRIAL_PR             its prescaler: LSI 32 kHz / 256 x 4096 = about 32 s
 *   FS_SYSTEM_LOADER        the vector table of the chip's own ROM loader
 *   FS_TORN_BUS_FAULT       a torn flash word is a bus fault when read (H7):
 *                           ignored with BFHFNMIGN, the read gives other data
 *   FS_FLASH_ERRORS_*       flash error flags cleared before the jump
 *   FS_TORN_NMI             a torn flash word is a double ECC error, which
 *                           raises an NMI and may give the stored data (G4,
 *                           H5, U5, L5): the NMI handler clears FS_ECC_FLAGS
 *                           in FS_ECCR and notes it, and the copy or mark read
 *                           while it happened is not used. The flags are also
 *                           cleared first: a left-over single-error flag stops
 *                           a double error from being flagged (RM0456 7.3.2).
 *   FS_ECCC_AT, FS_ECCC_FLAG  where the single-error flag is, if not in FS_ECCR (H5)
 *   FS_LOADER_REMAP*        set before starting the ROM loader (G4)
 *   FS_FLASH_ACR*           a flash data cache that is off while the first stage
 *                           reads (G4)
 *
 * FIRST_STAGE_ECC_FLAGS overrides FS_ECC_FLAGS: ECCD2/ECCC2 (bits 29, 28) exist
 * only on G4 and L5 parts with two banks; the default writes them too, which
 * a single-bank part ignores.
 *
 * FROZEN per family once boards carry the first stage: add families, never
 * change one.
 */

/* A board may name its own ROM loader address (H5: it depends on the part). */
#ifdef FIRST_STAGE_SYSTEM_LOADER
#define FS_SYSTEM_LOADER_OVERRIDE FIRST_STAGE_SYSTEM_LOADER
#endif

#if defined(FIRST_STAGE_CHIP_STM32H7)
/* STM32H72x/73x, RM0468. */
#define FS_IWDG_KR 0x58004800u /* IWDG1 */
#define FS_IWDG_PR 0x58004804u
#define FS_TRIAL_PR 6u
#define FS_SYSTEM_LOADER 0x1FF00000u /* what BOOT0 = 1 starts (BOOT_ADD1) */
#define FS_TORN_BUS_FAULT 1
#define FS_FLASH_ERRORS_AT 0x52002014u /* FLASH_CCR1 */
#define FS_FLASH_ERRORS 0x07800000u    /* RDPERR, RDSERR, SNECCERR, DBECCERR */
#define FS_TORN_NMI 0

#elif defined(FIRST_STAGE_CHIP_STM32G4)
/* STM32G4, RM0440 3.3.2, 3.7.7; IWDG 35.4; AN2606 G4 chapters. */
#define FS_IWDG_KR 0x40003000u
#define FS_IWDG_PR 0x40003004u
#define FS_TRIAL_PR 6u
#define FS_SYSTEM_LOADER 0x1FFF0000u
/* G47x/48x boot from either bank (BFB2): system memory is mapped at 0 before
 * the ROM loader starts (AN2606: SYSCFG_MEMRMP.MEM_MODE = 01). */
#define FS_LOADER_REMAP_CLOCK 0x40021060u /* RCC_APB2ENR */
#define FS_LOADER_REMAP_CLOCK_ON 0x00000001u /* SYSCFGEN */
#define FS_LOADER_REMAP 0x40010000u      /* SYSCFG_MEMRMP */
#define FS_LOADER_REMAP_SYSTEM 0x00000001u
#define FS_TORN_BUS_FAULT 0
#define FS_TORN_NMI 1
#define FS_ECCR 0x40022018u           /* FLASH_ECCR */
#define FS_ECC_FLAGS 0xF0000000u      /* ECCD, ECCC, ECCD2, ECCC2: write 1 to clear */
#define FS_FLASH_ACR 0x40022000u      /* FLASH_ACR: data cache on after reset */
#define FS_FLASH_ACR_DCEN (1u << 10)
#define FS_FLASH_ACR_DCRST (1u << 12)

#elif defined(FIRST_STAGE_CHIP_STM32U5)
/* STM32U5, RM0456 7.3.2 (ECC), 7.9 (FLASH_ECCR); TrustZone off: non-secure
 * addresses. */
#define FS_IWDG_KR 0x40003000u
#define FS_IWDG_PR 0x40003004u
#define FS_TRIAL_PR 6u
#define FS_SYSTEM_LOADER 0x0BF90000u
#define FS_TORN_BUS_FAULT 0
#define FS_TORN_NMI 1
#define FS_ECCR 0x40022030u           /* FLASH_ECCR */
#define FS_ECC_FLAGS 0xC0000000u      /* ECCD, ECCC */

#elif defined(FIRST_STAGE_CHIP_STM32L5)
/* STM32L5, RM0438 6.3.2, 6.9.11; TrustZone off. */
#define FS_IWDG_KR 0x40003000u
#define FS_IWDG_PR 0x40003004u
#define FS_TRIAL_PR 6u
#define FS_SYSTEM_LOADER 0x0BF90000u
#define FS_TORN_BUS_FAULT 0
#define FS_TORN_NMI 1
#define FS_ECCR 0x40022030u           /* FLASH_ECCR */
#define FS_ECC_FLAGS 0xF0000000u      /* ECCD, ECCC, ECCD2, ECCC2 */

#elif defined(FIRST_STAGE_CHIP_STM32H5)
/* STM32H5, RM0481 7.9.10 and FLASH_ECCCORR/ECCDETR; TrustZone off. The ROM
 * loader is at 0x0BF97000 on H523/533/562/563/573 and 0x0BFA4000 on H543/553
 * (AN2606): launchcore_add_first_stage(... SYSTEM_LOADER ...) sets it. */
#define FS_IWDG_KR 0x40003000u
#define FS_IWDG_PR 0x40003004u
#define FS_TRIAL_PR 6u
#define FS_SYSTEM_LOADER 0x0BF97000u
#define FS_TORN_BUS_FAULT 0
#define FS_TORN_NMI 1
#define FS_ECCR 0x40022104u           /* FLASH_ECCDETR */
#define FS_ECC_FLAGS 0x80000000u      /* ECCD */
#define FS_ECCC_AT 0x40022100u        /* FLASH_ECCCORR */
#define FS_ECCC_FLAG 0x40000000u      /* ECCC */

#else
#error "launchcore_add_first_stage: set CHIP (STM32H7, STM32G4, STM32H5, STM32U5, STM32L5)"
#endif

#ifdef FS_SYSTEM_LOADER_OVERRIDE
#undef FS_SYSTEM_LOADER
#define FS_SYSTEM_LOADER FS_SYSTEM_LOADER_OVERRIDE
#endif

#if FS_TORN_NMI
#ifdef FIRST_STAGE_ECC_FLAGS
#undef FS_ECC_FLAGS
#define FS_ECC_FLAGS FIRST_STAGE_ECC_FLAGS
#endif
#define FS_ECCD_MASK (FS_ECC_FLAGS & 0xA0000000u) /* ECCD, ECCD2 */
#endif
