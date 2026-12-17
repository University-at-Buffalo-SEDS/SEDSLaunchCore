#pragma once
/* A power loss while programming can leave flash words that fail their ECC, and
 * reading those is a bus fault. Between begin and end such a fault is only
 * remembered; end returns false if there was one. */
#include <stdbool.h>
#include <stdint.h>

#if defined(__arm__)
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
