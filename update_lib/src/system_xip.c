/*
 * Optional SystemInit for execute-in-place applications started by the
 * LaunchCore bootloader (upstreamed from H7-Prototype App/Src/system_xip.c).
 *
 * A vendor SystemInit() (and on STM32H7 ExitRun0Mode()) resets the clock tree
 * to the internal oscillator, turns off the PLLs and reprograms the supply.
 * That is wrong for an application the bootloader started: the bootloader
 * owns the supply/clock tree and the external-memory controller the CPU is
 * fetching this very code through. This SystemInit leaves clocks alone and:
 *
 *   1. enables the FPU (CP10/CP11 full access) when the build uses it;
 *   2. copies the RAM-resident code section (default .itcm_text: the flash
 *      programming routines) from its load address in the slot;
 *   3. copies the fast functions (.fast_text) and .dtcm_data of
 *      launchcore/fast.h, if the linker script has them;
 *   4. zeroes .dtcm_bss and .dma_buffer (NOLOAD sections the C runtime
 *      start-up does not clear);
 *   5. zeroes .ext_bss when launchcore_xip_external_ram_ready() says the
 *      external RAM is mapped;
 *   6. points VTOR at the slot's vector table, then DSB/ISB.
 *
 * Linker symbols (override the names with the macros below):
 *   LAUNCHCORE_XIP_SYM_VECTORS        __Vectors          required
 *   LAUNCHCORE_XIP_SYM_ITCM_START/END __itcm_start/_end  required when
 *   LAUNCHCORE_XIP_SYM_ITCM_LOAD      __itcm_load        LAUNCHCORE_XIP_COPY_ITCM
 *   __fast_text_start/_end/_load, __dtcm_data_start/_end/_load        optional
 *   LAUNCHCORE_XIP_SYM_DTCM_BSS_*     __dtcm_bss_start/_end      optional
 *   LAUNCHCORE_XIP_SYM_DMA_BUFFER_*   __dma_buffer_start/_end    optional
 *   LAUNCHCORE_XIP_SYM_EXT_BSS_*      __ext_bss_start/_end       optional
 * Optional regions are weak references: a linker script that does not define
 * them simply skips that step. All bounds must be 4-byte aligned.
 *
 * To keep the vendor SystemCoreClock / SystemCoreClockUpdate() (so a
 * regenerated CubeMX project keeps working), define
 * LAUNCHCORE_XIP_CMSIS_SYSTEM_FILE to the generated system file, e.g.
 * -DLAUNCHCORE_XIP_CMSIS_SYSTEM_FILE='"../../Core/Src/system_stm32h7xx.c"',
 * and exclude that file from the application target: it is compiled here with
 * its SystemInit() and ExitRun0Mode() renamed out of the way. Otherwise the
 * application must define SystemCoreClock itself.
 */
#include <stdbool.h>
#include <stdint.h>

#ifdef LAUNCHCORE_XIP_CMSIS_SYSTEM_FILE
#define SystemInit launchcore_cmsis_SystemInit_unused
#define ExitRun0Mode launchcore_cmsis_ExitRun0Mode_unused
#include LAUNCHCORE_XIP_CMSIS_SYSTEM_FILE
#undef SystemInit
#undef ExitRun0Mode
#endif

/* Copy the RAM-resident code section (needed by the XIP flash writer). */
#ifndef LAUNCHCORE_XIP_COPY_ITCM
#define LAUNCHCORE_XIP_COPY_ITCM 1
#endif
/* Provide an empty ExitRun0Mode() (STM32H7 CubeMX start-up calls it; the
 * supply configuration is write-once per power cycle and the bootloader set it). */
#ifndef LAUNCHCORE_XIP_EXIT_RUN0_MODE
#ifdef LAUNCHCORE_XIP_CMSIS_SYSTEM_FILE
#define LAUNCHCORE_XIP_EXIT_RUN0_MODE 1
#else
#define LAUNCHCORE_XIP_EXIT_RUN0_MODE 0
#endif
#endif

#ifndef LAUNCHCORE_XIP_SYM_VECTORS
#define LAUNCHCORE_XIP_SYM_VECTORS __Vectors
#endif
#ifndef LAUNCHCORE_XIP_SYM_ITCM_START
#define LAUNCHCORE_XIP_SYM_ITCM_START __itcm_start
#endif
#ifndef LAUNCHCORE_XIP_SYM_ITCM_END
#define LAUNCHCORE_XIP_SYM_ITCM_END __itcm_end
#endif
#ifndef LAUNCHCORE_XIP_SYM_ITCM_LOAD
#define LAUNCHCORE_XIP_SYM_ITCM_LOAD __itcm_load
#endif
#ifndef LAUNCHCORE_XIP_SYM_DTCM_BSS_START
#define LAUNCHCORE_XIP_SYM_DTCM_BSS_START __dtcm_bss_start
#endif
#ifndef LAUNCHCORE_XIP_SYM_DTCM_BSS_END
#define LAUNCHCORE_XIP_SYM_DTCM_BSS_END __dtcm_bss_end
#endif
#ifndef LAUNCHCORE_XIP_SYM_DMA_BUFFER_START
#define LAUNCHCORE_XIP_SYM_DMA_BUFFER_START __dma_buffer_start
#endif
#ifndef LAUNCHCORE_XIP_SYM_DMA_BUFFER_END
#define LAUNCHCORE_XIP_SYM_DMA_BUFFER_END __dma_buffer_end
#endif
#ifndef LAUNCHCORE_XIP_SYM_EXT_BSS_START
#define LAUNCHCORE_XIP_SYM_EXT_BSS_START __ext_bss_start
#endif
#ifndef LAUNCHCORE_XIP_SYM_EXT_BSS_END
#define LAUNCHCORE_XIP_SYM_EXT_BSS_END __ext_bss_end
#endif

#define LC_SCB_VTOR (*(volatile uint32_t *)0xE000ED08u)
#define LC_SCB_CPACR (*(volatile uint32_t *)0xE000ED88u)

extern uint32_t LAUNCHCORE_XIP_SYM_VECTORS[];
#if LAUNCHCORE_XIP_COPY_ITCM
extern uint8_t LAUNCHCORE_XIP_SYM_ITCM_START[], LAUNCHCORE_XIP_SYM_ITCM_END[], LAUNCHCORE_XIP_SYM_ITCM_LOAD[];
#endif
extern uint8_t __fast_text_start[] __attribute__((weak)), __fast_text_end[] __attribute__((weak));
extern uint8_t __fast_text_load[] __attribute__((weak));
extern uint8_t __dtcm_data_start[] __attribute__((weak)), __dtcm_data_end[] __attribute__((weak));
extern uint8_t __dtcm_data_load[] __attribute__((weak));
extern uint8_t LAUNCHCORE_XIP_SYM_DTCM_BSS_START[] __attribute__((weak));
extern uint8_t LAUNCHCORE_XIP_SYM_DTCM_BSS_END[] __attribute__((weak));
extern uint8_t LAUNCHCORE_XIP_SYM_DMA_BUFFER_START[] __attribute__((weak));
extern uint8_t LAUNCHCORE_XIP_SYM_DMA_BUFFER_END[] __attribute__((weak));
extern uint8_t LAUNCHCORE_XIP_SYM_EXT_BSS_START[] __attribute__((weak));
extern uint8_t LAUNCHCORE_XIP_SYM_EXT_BSS_END[] __attribute__((weak));

/* Whether the external RAM holding .ext_bss is mapped. Runs before .data and
 * .bss are initialised. H7-Prototype checks the bootloader mailbox:
 *   mailbox valid && (flags & BOARD_BOOT_FLAG_HYPERRAM_OK) */
bool launchcore_xip_external_ram_ready(void);

__attribute__((weak)) bool launchcore_xip_external_ram_ready(void)
{
    return true;
}

/* volatile: never a call to memcpy or memset, which may be one of the fast
 * functions that are not there yet. */
static void copy_words(uint8_t *dst, const uint8_t *src, uint8_t *end)
{
    volatile uint32_t *d = (volatile uint32_t *)dst;
    const volatile uint32_t *s = (const volatile uint32_t *)src;
    while ((uint8_t *)d < end) *d++ = *s++;
}

static void zero_words(uint8_t *dst, uint8_t *end)
{
    volatile uint32_t *d = (volatile uint32_t *)dst;
    while ((uint8_t *)d < end) *d++ = 0u;
}

#if LAUNCHCORE_XIP_EXIT_RUN0_MODE
void ExitRun0Mode(void)
{
    /* Supply configuration is write-once per power cycle and was set by the
     * bootloader. Nothing to do. */
}
#endif

void SystemInit(void)
{
#if defined(__FPU_PRESENT) && defined(__FPU_USED)
#if (__FPU_PRESENT == 1) && (__FPU_USED == 1)
    LC_SCB_CPACR |= ((3UL << (10 * 2)) | (3UL << (11 * 2)));
#endif
#elif defined(__ARM_FP)
    LC_SCB_CPACR |= ((3UL << (10 * 2)) | (3UL << (11 * 2)));
#endif
#if LAUNCHCORE_XIP_COPY_ITCM
    /* Code that programs the flash must not execute from it. */
    copy_words(LAUNCHCORE_XIP_SYM_ITCM_START, LAUNCHCORE_XIP_SYM_ITCM_LOAD, LAUNCHCORE_XIP_SYM_ITCM_END);
#endif
    copy_words(__fast_text_start, __fast_text_load, __fast_text_end);
    copy_words(__dtcm_data_start, __dtcm_data_load, __dtcm_data_end);
    zero_words(LAUNCHCORE_XIP_SYM_DTCM_BSS_START, LAUNCHCORE_XIP_SYM_DTCM_BSS_END);
    zero_words(LAUNCHCORE_XIP_SYM_DMA_BUFFER_START, LAUNCHCORE_XIP_SYM_DMA_BUFFER_END);
    if (launchcore_xip_external_ram_ready())
        zero_words(LAUNCHCORE_XIP_SYM_EXT_BSS_START, LAUNCHCORE_XIP_SYM_EXT_BSS_END);

    LC_SCB_VTOR = (uint32_t)(uintptr_t)LAUNCHCORE_XIP_SYM_VECTORS;
    __asm volatile("dsb 0xF" ::: "memory");
    __asm volatile("isb 0xF" ::: "memory");
}
