/*
 * Cortex-M (ARMv7-M / ARMv8-M Mainline) platform hooks for the XIP flash
 * writer. Architectural registers only, no device header, so the same file
 * serves every STM32 family with a DWT cycle counter.
 *
 * Matches H7-Prototype: PRIMASK critical section with DSB/ISB on both edges
 * (crit_enter/crit_exit in App/Src/hyperflash_app.c), DWT cycle counter
 * (hb_cycle_counter_init), SystemCoreClock for slice budgets, and D-cache
 * invalidation by 32-byte line when the D-cache is enabled (dcache_invalidate
 * in Bootloader/storage_board.c).
 *
 * launchcore_xip_yield(), launchcore_xip_millis() and
 * launchcore_xip_dcache_invalidate() are weak: override them in the
 * application (an RTOS yield, HAL_GetTick(), ...). The critical-section hooks
 * are strong; replace this file to change them (they must stay in RAM).
 */
#include "launchcore/xip_flash_writer.h"

#define LC_REG(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
#define LC_DEMCR LC_REG(0xE000EDFCu)
#define LC_DEMCR_TRCENA (1u << 24)
#define LC_DWT_CTRL LC_REG(0xE0001000u)
#define LC_DWT_CYCCNT LC_REG(0xE0001004u)
#define LC_DWT_LAR LC_REG(0xE0001FB0u)
#define LC_SCB_CCR LC_REG(0xE000ED14u)
#define LC_SCB_CCR_DC (1u << 16)
#define LC_SCB_DCIMVAC LC_REG(0xE000EF5Cu)
#define LC_DCACHE_LINE 32u

extern uint32_t SystemCoreClock;

/* Macros, not functions: at -O0 a helper would be an out-of-line call into
 * the flash from the RAM-resident hooks. */
#define lc_dsb() __asm volatile("dsb 0xF" ::: "memory")
#define lc_isb() __asm volatile("isb 0xF" ::: "memory")

LAUNCHCORE_XIP_FASTCODE uint32_t launchcore_xip_crit_enter(void)
{
    uint32_t primask;
    __asm volatile("mrs %0, primask" : "=r"(primask)::"memory");
    __asm volatile("cpsid i" ::: "memory");
    lc_dsb();
    lc_isb();
    return primask;
}

LAUNCHCORE_XIP_FASTCODE void launchcore_xip_crit_exit(uint32_t state)
{
    lc_dsb();
    lc_isb();
    if (state == 0u) __asm volatile("cpsie i" ::: "memory");
}

LAUNCHCORE_XIP_FASTCODE uint32_t launchcore_xip_cycles(void)
{
    return LC_DWT_CYCCNT;
}

void launchcore_xip_cycle_counter_init(void)
{
    LC_DEMCR |= LC_DEMCR_TRCENA;
    LC_DWT_LAR = 0xC5ACCE55u; /* unlock on parts that require it; ignored otherwise */
    LC_DWT_CYCCNT = 0u;
    LC_DWT_CTRL |= 1u; /* CYCCNTENA */
}

uint32_t launchcore_xip_cpu_hz(void)
{
    return SystemCoreClock;
}

/* Between erase slices. Bare metal: return immediately (interrupts were
 * re-enabled for the gap). RTOS applications sleep one tick from a thread,
 * as H7-Prototype does with ThreadX:
 *   void launchcore_xip_yield(void)
 *   { if (tx_thread_identify() != TX_NULL) tx_thread_sleep(1); } */
__attribute__((weak)) void launchcore_xip_yield(void)
{
}

/* Milliseconds from the cycle counter, for bare-metal builds. Correct as long
 * as it is called at least once per counter wrap (2^32 cycles, ~7.8 s at
 * 550 MHz), which the erase loop does. HAL applications override it with
 * HAL_GetTick(). */
__attribute__((weak)) uint32_t launchcore_xip_millis(void)
{
    static uint32_t last;
    static uint64_t total;
    const uint32_t now = LC_DWT_CYCCNT;
    total += (uint32_t)(now - last);
    last = now;
    const uint32_t per_ms = SystemCoreClock / 1000u;
    return per_ms != 0u ? (uint32_t)(total / per_ms) : 0u;
}

__attribute__((weak)) void launchcore_xip_dcache_invalidate(uint32_t addr, uint32_t len)
{
    if ((LC_SCB_CCR & LC_SCB_CCR_DC) == 0u || len == 0u) return;
    const uint32_t start = addr & ~(LC_DCACHE_LINE - 1u);
    const uint32_t end = (addr + len + LC_DCACHE_LINE - 1u) & ~(LC_DCACHE_LINE - 1u);
    lc_dsb();
    for (uint32_t a = start; a != end; a += LC_DCACHE_LINE) LC_SCB_DCIMVAC = a;
    lc_dsb();
    lc_isb();
}
