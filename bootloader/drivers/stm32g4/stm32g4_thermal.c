/* STM32G4 thermal pieces: see launchcore/drivers/stm32g4_thermal.h. */
#include "launchcore/drivers/stm32g4_thermal.h"

int16_t launchcore_stm32g4_ts_to_dc(uint32_t ts_raw, uint32_t vrefint_raw, uint32_t ts_cal1,
    uint32_t ts_cal2, uint32_t vrefint_cal)
{
    /* 12-bit readings and calibration values; an erased value reads 0xFFFF.
     * VREFINT under half its calibration value would mean VDDA above 6 V:
     * a failed conversion. That bound also keeps the sums below in 32 bits. */
    if (ts_raw > 4095u || vrefint_raw > 4095u || vrefint_cal == 0u || vrefint_cal > 4095u ||
        ts_cal2 > 4095u || ts_cal1 >= ts_cal2 || vrefint_raw * 2u < vrefint_cal) {
        return INT16_MIN;
    }
    /* The reading at the calibration VDDA (3.0 V), in sixteenths of a count:
     * at most 4095 * 4095 * 16 before the division, 4095 * 32 after it. */
    const int32_t ts16 = (int32_t)((ts_raw * vrefint_cal * 16u + vrefint_raw / 2u) / vrefint_raw);
    const int32_t num = (ts16 - (int32_t)(ts_cal1 * 16u)) *
        (LAUNCHCORE_STM32G4_TS_CAL2_DC - LAUNCHCORE_STM32G4_TS_CAL1_DC);
    const int32_t den = (int32_t)((ts_cal2 - ts_cal1) * 16u);
    const int32_t dc = LAUNCHCORE_STM32G4_TS_CAL1_DC + (num >= 0 ? num + den / 2 : num - den / 2) / den;
    if (dc <= -1000 || dc >= 2500) return INT16_MIN; /* not a chip temperature */
    return (int16_t)dc;
}

#if defined(LAUNCHCORE_STM32G4_HW) && LAUNCHCORE_STM32G4_HW
#include "stm32g4xx.h"

/* Bounded waits: about 30 ms at the 16 MHz reset clock, 3 ms at 170 MHz; a
 * conversion takes 160 us at 16 MHz (HCLK/4, 653 ADC cycles). */
#define WAIT_LOOPS 100000u
#define TS_CHANNEL 16u      /* ADC1_IN16: temperature sensor (VSENSESEL) */
#define VREFINT_CHANNEL 18u /* ADC1_IN18: VREFINT (VREFEN) */
#define SMP_640_5 7u        /* 640.5 ADC cycles: 160 us at 4 MHz, 15 us at 42.5 MHz */
/* Datasheet / LL_ADC_DELAY_*: regulator 20 us, temperature sensor 120 us,
 * VREFINT 12 us; 4 ADC cycles between the end of calibration and ADEN. */
#define ADC_REGULATOR_US 20u
#define TS_START_US 120u

static bool s_adc_on;

static void spin_us(uint32_t us)
{
    /* At least one core cycle per count: never shorter than asked. */
    volatile uint32_t n = (SystemCoreClock / 1000000u + 1u) * us;
    while (n != 0u) --n;
}

static bool wait_bits(volatile uint32_t *reg, uint32_t mask, bool set)
{
    for (uint32_t i = 0u; i < WAIT_LOOPS; ++i) {
        if (((*reg & mask) != 0u) == set) return true;
    }
    return false;
}

static bool adc_start(void)
{
    RCC->AHB2ENR |= RCC_AHB2ENR_ADC12EN;
    (void)RCC->AHB2ENR;
    /* Both ADCs are off after reset, as CKMODE needs. HCLK/4: synchronous, so
     * no kernel clock (ADC12SEL is "none" after reset), and at most 42.5 MHz
     * at 170 MHz, under the 60 MHz limit. VREFBUF stays off: VREF+ is the
     * board's, and VREFINT measures VDDA. */
    ADC12_COMMON->CCR = ADC_CCR_CKMODE_0 | ADC_CCR_CKMODE_1 | ADC_CCR_VSENSESEL | ADC_CCR_VREFEN;
    ADC1->CR = 0u; /* DEEPPWD off */
    ADC1->CR = ADC_CR_ADVREGEN;
    spin_us(ADC_REGULATOR_US);
    ADC1->CR = ADC_CR_ADVREGEN | ADC_CR_ADCAL; /* single-ended calibration */
    if (!wait_bits(&ADC1->CR, ADC_CR_ADCAL, false)) return false;
    spin_us(1u); /* 4 ADC cycles = 16 HCLK cycles */
    ADC1->ISR = ADC_ISR_ADRDY;
    ADC1->CR = ADC_CR_ADVREGEN | ADC_CR_ADEN;
    if (!wait_bits(&ADC1->ISR, ADC_ISR_ADRDY, true)) return false;
    /* CFGR stays at reset: 12 bits, right aligned, single, software start. */
    ADC1->SMPR2 = (SMP_640_5 << (3u * (TS_CHANNEL - 10u))) |
                  (SMP_640_5 << (3u * (VREFINT_CHANNEL - 10u)));
    spin_us(TS_START_US); /* the sensor started with VSENSESEL above; whole time anyway */
    s_adc_on = true;
    return true;
}

static bool convert(uint32_t channel, uint32_t *out)
{
    ADC1->SQR1 = channel << ADC_SQR1_SQ1_Pos; /* one conversion */
    ADC1->ISR = ADC_ISR_EOC | ADC_ISR_EOS | ADC_ISR_OVR;
    ADC1->CR = ADC_CR_ADVREGEN | ADC_CR_ADEN | ADC_CR_ADSTART;
    if (!wait_bits(&ADC1->ISR, ADC_ISR_EOC, true)) return false;
    *out = ADC1->DR & 0xFFFu;
    return wait_bits(&ADC1->CR, ADC_CR_ADSTART, false);
}

int16_t launchcore_stm32g4_adc_read_dc(void)
{
    if (!s_adc_on && !adc_start()) {
        launchcore_stm32g4_adc_stop(); /* try again from reset next time */
        return INT16_MIN;
    }
    uint32_t ts = 0u, vref = 0u;
    if (!convert(TS_CHANNEL, &ts) || !convert(VREFINT_CHANNEL, &vref)) {
        launchcore_stm32g4_adc_stop(); /* a stuck conversion: start again from reset next time */
        return INT16_MIN;
    }
    return launchcore_stm32g4_ts_to_dc(ts, vref,
        *(const volatile uint16_t *)LAUNCHCORE_STM32G4_TS_CAL1_ADDR,
        *(const volatile uint16_t *)LAUNCHCORE_STM32G4_TS_CAL2_ADDR,
        *(const volatile uint16_t *)LAUNCHCORE_STM32G4_VREFINT_CAL_ADDR);
}

void launchcore_stm32g4_adc_stop(void)
{
    if ((RCC->AHB2ENR & RCC_AHB2ENR_ADC12EN) == 0u) return;
    /* As after reset (ADC1, ADC2 and their common registers: CCR, CKMODE,
     * DEEPPWD on, regulator off), for the application's own ADC setup. */
    RCC->AHB2RSTR |= RCC_AHB2RSTR_ADC12RST;
    (void)RCC->AHB2RSTR;
    RCC->AHB2RSTR &= ~RCC_AHB2RSTR_ADC12RST;
    RCC->AHB2ENR &= ~RCC_AHB2ENR_ADC12EN;
    (void)RCC->AHB2ENR;
    s_adc_on = false;
}

void launchcore_stm32g4_pause_ms(uint32_t ms, void (*feed_watchdog)(void))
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

#define BACKUP_CLOCKS (RCC_APB1ENR1_PWREN | RCC_APB1ENR1_RTCAPBEN)

/* PWR and RTC/TAMP APB clocks on, backup-domain writes allowed (DBP set and
 * seen set, RM0440 "Backup domain access"). */
static volatile uint32_t *backup_register(void)
{
    RCC->APB1ENR1 |= BACKUP_CLOCKS;
    (void)RCC->APB1ENR1;
    PWR->CR1 |= PWR_CR1_DBP;
    for (uint32_t i = 0u; i < WAIT_LOOPS && (PWR->CR1 & PWR_CR1_DBP) == 0u; ++i) {
    }
    return &TAMP->BKP0R + LAUNCHCORE_STM32G4_THERMAL_BKP;
}

bool launchcore_stm32g4_take_thermal_marker(void)
{
    const uint32_t clocks = RCC->APB1ENR1 & BACKUP_CLOCKS;
    const uint32_t dbp = (clocks & RCC_APB1ENR1_PWREN) != 0u ? PWR->CR1 & PWR_CR1_DBP : 0u;
    volatile uint32_t *bkp = backup_register();
    const bool marked = *bkp == LAUNCHCORE_STM32G4_THERMAL_MAGIC;
    if (marked) *bkp = 0u;
    /* Leave DBP and the clocks as found: the application sets up its own. */
    if (dbp == 0u) PWR->CR1 &= ~PWR_CR1_DBP;
    RCC->APB1ENR1 = (RCC->APB1ENR1 & ~BACKUP_CLOCKS) | clocks;
    (void)RCC->APB1ENR1;
    return marked;
}

void launchcore_stm32g4_thermal_power_down(void)
{
    *backup_register() = LAUNCHCORE_STM32G4_THERMAL_MAGIC;
    __disable_irq();
    /* The IWDG starts the chip again; it keeps running in Standby. Start it if
     * nothing did (a start command does nothing to a running one), and give it
     * about 4 s either way. */
    IWDG->KR = 0xCCCCu;
    IWDG->KR = 0x5555u;
    IWDG->PR = LAUNCHCORE_STM32G4_THERMAL_IWDG_PR;
    IWDG->RLR = LAUNCHCORE_STM32G4_THERMAL_IWDG_RLR;
    /* An update takes a few prescaled LSI cycles of the OLD prescaler (the
     * application's /256 after a warm reset: up to ~40 ms), so wait longer than
     * the other bounded waits: 10x, about 0.3-0.4 s at 16 MHz. */
    for (uint32_t i = 0u; i < 10u * WAIT_LOOPS && (IWDG->SR & (IWDG_SR_PVU | IWDG_SR_RVU)) != 0u; ++i) {
    }
    IWDG->KR = 0xAAAAu;
    /* Standby: nothing may be pending, or WFI returns at once. */
    SysTick->CTRL = 0u;
    for (uint32_t i = 0u; i < sizeof(NVIC->ICER) / sizeof(NVIC->ICER[0]); ++i) {
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
    /* A set wake-up flag would end Standby at once (RM0440 "Standby mode"). */
    PWR->SCR = PWR_SCR_CWUF | PWR_SCR_CSBF;
    PWR->CR1 = (PWR->CR1 & ~PWR_CR1_LPMS_Msk) | (3u << PWR_CR1_LPMS_Pos); /* 011: Standby */
    (void)PWR->CR1;
    SCB->SCR |= SCB_SCR_SLEEPDEEP_Msk;
    for (;;) {
        __DSB();
        __ISB();
        __WFI();
    }
}

#endif /* LAUNCHCORE_STM32G4_HW */
