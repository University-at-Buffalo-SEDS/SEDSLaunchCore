/* STM32H7 thermal pieces: see launchcore/drivers/stm32h7_thermal.h. */
#include "launchcore/drivers/stm32h7_thermal.h"

#define D1CPRE_POS 8u
#define D1CPRE_MASK (0xFu << D1CPRE_POS)
#define HPRE_MASK 0xFu

int16_t launchcore_stm32h7_dts_to_dc(uint32_t pclk_hz, uint32_t smp_time, uint32_t mfreq,
    uint32_t t0valr1, uint32_t rampvalr)
{
    const uint32_t t0_code = (t0valr1 >> 16) & 0x3u;
    const uint32_t fmt0_hz = (t0valr1 & 0xFFFFu) * 100u;
    const uint32_t ramp = rampvalr & 0xFFFFu; /* Hz per degree C */
    mfreq &= 0xFFFFu;
    if (smp_time == 0u || mfreq == 0u || ramp == 0u || fmt0_hz == 0u || pclk_hz == 0u) return INT16_MIN;
    int32_t t0_dc;
    if (t0_code == 0u) {
        t0_dc = 300; /* 30 C */
    } else if (t0_code == 1u) {
        t0_dc = 1300; /* 130 C */
    } else {
        return INT16_MIN;
    }
    /* 64-bit: pclk * smp_time / mfreq can be large when the count is tiny. */
    const int64_t freq_hz = (int64_t)pclk_hz * (int64_t)smp_time / (int64_t)mfreq;
    const int64_t dc = (int64_t)t0_dc + (freq_hz - (int64_t)fmt0_hz) * 10 / (int64_t)ramp;
    if (dc <= -1000 || dc >= 2500) return INT16_MIN; /* not a chip temperature */
    return (int16_t)dc;
}

uint32_t launchcore_stm32h7_d1cfgr_for_step(uint32_t full_d1cfgr, uint8_t clock_step)
{
    const uint32_t d1cpre = (full_d1cfgr & D1CPRE_MASK) >> D1CPRE_POS;
    const uint32_t hpre = full_d1cfgr & HPRE_MASK;
    /* Codes: 0xxx = /1, 1000 = /2, 1001 = /4, 1010 = /8, 1011 = /16, then
     * 1100 = /64: halving is one code lower only from /2 to /16. */
    if (clock_step == 0u || d1cpre >= 8u || hpre < 8u || hpre > 11u) return full_d1cfgr;
    const uint32_t new_hpre = hpre == 8u ? 0u : hpre - 1u;
    return (full_d1cfgr & ~(D1CPRE_MASK | HPRE_MASK)) | (8u << D1CPRE_POS) | new_hpre;
}

#if defined(LAUNCHCORE_STM32H7_HW) && LAUNCHCORE_STM32H7_HW
#include "stm32h7xx.h"

#define WAIT_LOOPS 500000u /* bounded waits: a few ms at 520 MHz, under 100 ms at 64 MHz */

static bool s_dts_on;
static uint32_t s_dts_pclk;
static uint32_t s_full_d1cfgr;
static uint32_t s_full_core_hz;
static uint8_t s_clock_step;

static uint32_t pclk4_hz(void)
{
    static const uint8_t hpre_shift[8] = {1u, 2u, 3u, 4u, 6u, 7u, 8u, 9u};
    const uint32_t hpre = RCC->D1CFGR & HPRE_MASK;
    const uint32_t hclk = hpre < 8u ? SystemCoreClock : SystemCoreClock >> hpre_shift[hpre - 8u];
    const uint32_t d3ppre = (RCC->D3CFGR & RCC_D3CFGR_D3PPRE_Msk) >> RCC_D3CFGR_D3PPRE_Pos;
    return d3ppre < 4u ? hclk : hclk >> (d3ppre - 3u);
}

static bool wait_end_of_measurement(void)
{
    DTS->ICIFR = DTS_ICIFR_TS1_CITEF;
    for (uint32_t i = 0u; i < WAIT_LOOPS; ++i) {
        if ((DTS->SR & DTS_SR_TS1_ITEF) != 0u) return true;
    }
    return false;
}

/* The application's settings (CubeMX MX_DTS_Init): PCLK reference, divider 1,
 * one sampling period, software start, continuous. */
static bool dts_start(void)
{
    RCC->APB4ENR |= RCC_APB4ENR_DTSEN;
    (void)RCC->APB4ENR;
    DTS->CFGR1 = (1u << DTS_CFGR1_HSREF_CLK_DIV_Pos) | (1u << DTS_CFGR1_TS1_SMP_TIME_Pos);
    DTS->CFGR1 |= DTS_CFGR1_TS1_EN;
    uint32_t i = 0u;
    while ((DTS->SR & DTS_SR_TS1_RDY) == 0u) {
        if (++i >= WAIT_LOOPS) return false;
    }
    DTS->CFGR1 |= DTS_CFGR1_TS1_START;
    s_dts_on = true;
    s_dts_pclk = pclk4_hz();
    /* A whole measurement at this clock before the first reading. */
    (void)wait_end_of_measurement();
    return wait_end_of_measurement();
}

int16_t launchcore_stm32h7_dts_read_dc(void)
{
    if (!s_dts_on && !dts_start()) return INT16_MIN;
    const uint32_t pclk = pclk4_hz();
    if (pclk != s_dts_pclk) {
        /* The clock changed: the measurement under way counted at the old
         * one. Wait for one made wholly at the new clock. */
        (void)wait_end_of_measurement();
        if (!wait_end_of_measurement()) return INT16_MIN;
        s_dts_pclk = pclk;
    }
    const uint32_t smp = (DTS->CFGR1 >> DTS_CFGR1_TS1_SMP_TIME_Pos) & 0xFu;
    return launchcore_stm32h7_dts_to_dc(pclk, smp, DTS->DR, DTS->T0VALR1, DTS->RAMPVALR);
}

void launchcore_stm32h7_dts_stop(void)
{
    if (!s_dts_on) return;
    /* As after reset, for the application's own DTS setup. */
    RCC->APB4RSTR |= RCC_APB4RSTR_DTSRST;
    RCC->APB4RSTR &= ~RCC_APB4RSTR_DTSRST;
    RCC->APB4ENR &= ~RCC_APB4ENR_DTSEN;
    s_dts_on = false;
}

void launchcore_stm32h7_set_clock_step(uint8_t clock_step)
{
    if (s_clock_step == 0u) {
        s_full_d1cfgr = RCC->D1CFGR;
        s_full_core_hz = SystemCoreClock;
    }
    if (clock_step == s_clock_step) return;
    const uint32_t want = launchcore_stm32h7_d1cfgr_for_step(s_full_d1cfgr, clock_step);
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    /* Two writes, ordered so the AHB clock only ever drops in between: nothing
     * says both dividers switch at the same moment. Slowing: D1CPRE first, then
     * HPRE; speeding up: HPRE first, then D1CPRE. */
    const uint32_t now = RCC->D1CFGR;
    const uint32_t mid = want == s_full_d1cfgr
        ? (now & ~HPRE_MASK) | (want & HPRE_MASK)
        : (now & ~D1CPRE_MASK) | (want & D1CPRE_MASK);
    RCC->D1CFGR = mid;
    while (RCC->D1CFGR != mid) {
    }
    RCC->D1CFGR = want;
    while (RCC->D1CFGR != want) {
    }
    SystemCoreClock = want == s_full_d1cfgr ? s_full_core_hz : s_full_core_hz / 2u;
    s_clock_step = clock_step;
    __set_PRIMASK(primask);
}

void launchcore_stm32h7_pause_ms(uint32_t ms, void (*feed_watchdog)(void))
{
    if (ms == 0u) return;
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    const uint32_t ctrl = SysTick->CTRL, load = SysTick->LOAD;
    SysTick->LOAD = SystemCoreClock / 1000u - 1u;
    SysTick->VAL = 0u;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_TICKINT_Msk | SysTick_CTRL_ENABLE_Msk;
    for (uint32_t i = 0u; i < ms; ++i) {
        /* With interrupts masked, WFI returns at the pending SysTick without
         * running a handler; another pending interrupt only makes this busy. */
        while ((SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk) == 0u) __WFI();
        SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
        if (feed_watchdog != 0) feed_watchdog();
    }
    SysTick->CTRL = ctrl & (SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_TICKINT_Msk | SysTick_CTRL_ENABLE_Msk);
    SysTick->LOAD = load;
    SysTick->VAL = 0u;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
    __set_PRIMASK(primask);
}

static volatile uint32_t *backup_register(void)
{
    PWR->CR1 |= PWR_CR1_DBP;
    for (uint32_t i = 0u; i < WAIT_LOOPS && (PWR->CR1 & PWR_CR1_DBP) == 0u; ++i) {
    }
    RCC->APB4ENR |= RCC_APB4ENR_RTCAPBEN;
    (void)RCC->APB4ENR;
    return &RTC->BKP0R + LAUNCHCORE_STM32H7_THERMAL_BKP;
}

bool launchcore_stm32h7_take_thermal_marker(void)
{
    volatile uint32_t *bkp = backup_register();
    if (*bkp != LAUNCHCORE_STM32H7_THERMAL_MAGIC) return false;
    *bkp = 0u;
    return true;
}

void launchcore_stm32h7_thermal_power_down(void)
{
    *backup_register() = LAUNCHCORE_STM32H7_THERMAL_MAGIC;
    __disable_irq();
    /* The watchdog starts the chip again; it keeps running in Standby. Start it
     * if nothing did (a start command does nothing to a running one), and give
     * it about 4 s either way. */
    IWDG1->KR = 0xCCCCu;
    IWDG1->KR = 0x5555u;
    IWDG1->PR = LAUNCHCORE_STM32H7_THERMAL_IWDG_PR;
    IWDG1->RLR = LAUNCHCORE_STM32H7_THERMAL_IWDG_RLR;
    for (uint32_t i = 0u; i < WAIT_LOOPS && (IWDG1->SR & (IWDG_SR_PVU | IWDG_SR_RVU)) != 0u; ++i) {
    }
    IWDG1->KR = 0xAAAAu;
    /* Standby: nothing may be pending, or WFI returns at once. */
    SysTick->CTRL = 0u;
    for (uint32_t i = 0u; i < sizeof(NVIC->ICER) / sizeof(NVIC->ICER[0]); ++i) {
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
    PWR->WKUPCR = 0x3Fu;
    PWR->CPUCR |= PWR_CPUCR_CSSF;
    PWR->CPUCR |= PWR_CPUCR_PDDS_D1 | PWR_CPUCR_PDDS_D2 | PWR_CPUCR_PDDS_D3;
    SCB->SCR |= SCB_SCR_SLEEPDEEP_Msk;
    for (;;) {
        __DSB();
        __ISB();
        __WFI();
    }
}

#endif /* LAUNCHCORE_STM32H7_HW */
