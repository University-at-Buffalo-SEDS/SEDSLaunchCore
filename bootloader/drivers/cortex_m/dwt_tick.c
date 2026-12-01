/* DWT cycle-counter time base; see launchcore/drivers/cortex_m_dwt.h. */
#include "launchcore/drivers/cortex_m_dwt.h"

#ifdef LAUNCHCORE_DWT_HAL_HEADER
#include LAUNCHCORE_DWT_HAL_HEADER
#endif

uint32_t launchcore_dwt_tick_update(launchcore_dwt_tick_t *t, uint32_t now, uint32_t core_hz)
{
    uint32_t per_ms = core_hz / 1000u;
    if (per_ms == 0u) per_ms = 64000u;
    const uint32_t delta = now - t->last; /* wraps with the 32-bit counter */
    t->last = now;
    t->ms += delta / per_ms;
    t->cycles += delta % per_ms;
    while (t->cycles >= per_ms) { /* also after a clock change */
        t->cycles -= per_ms;
        ++t->ms;
    }
    return t->ms;
}

static launchcore_dwt_tick_t s_tick;

#if defined(__arm__) || defined(__thumb__)

#define DEMCR (*(volatile uint32_t *)0xE000EDFCu)
#define DEMCR_TRCENA (1u << 24)
#define DWT_CTRL (*(volatile uint32_t *)0xE0001000u)
#define DWT_CTRL_CYCCNTENA 1u
#define DWT_CYCCNT (*(volatile uint32_t *)0xE0001004u)
#define DWT_LAR (*(volatile uint32_t *)0xE0001FB0u)

void launchcore_dwt_init(void)
{
    DEMCR |= DEMCR_TRCENA;
    DWT_LAR = 0xC5ACCE55u; /* unlock on parts that require it; ignored otherwise */
    DWT_CYCCNT = 0u;
    DWT_CTRL |= DWT_CTRL_CYCCNTENA;
    s_tick.ms = 0u;
    s_tick.cycles = 0u;
    s_tick.last = DWT_CYCCNT;
}

uint32_t launchcore_dwt_cycles(void)
{
    return DWT_CYCCNT;
}

#else

void launchcore_dwt_init(void)
{
    s_tick.ms = 0u;
    s_tick.cycles = 0u;
    s_tick.last = 0u;
}

uint32_t launchcore_dwt_cycles(void)
{
    return 0u;
}

#endif

uint32_t launchcore_dwt_millis(uint32_t core_hz)
{
    return launchcore_dwt_tick_update(&s_tick, launchcore_dwt_cycles(), core_hz);
}

void launchcore_dwt_delay_ms(uint32_t ms, uint32_t core_hz)
{
#if defined(__arm__) || defined(__thumb__)
    const uint32_t start = launchcore_dwt_millis(core_hz);
    while (launchcore_dwt_millis(core_hz) - start < ms) {
    }
#else
    (void)ms;
    (void)core_hz;
#endif
}

#ifdef LAUNCHCORE_DWT_HAL_HEADER
uint32_t HAL_GetTick(void)
{
    return launchcore_dwt_millis(SystemCoreClock);
}

HAL_StatusTypeDef HAL_InitTick(uint32_t TickPriority)
{
    (void)TickPriority;
    return HAL_OK;
}
#endif
