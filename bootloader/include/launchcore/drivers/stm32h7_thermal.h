#pragma once
/*
 * STM32H7 pieces for bootloader thermal protection (launchcore/thermal.h,
 * docs/thermal.md). Implementation: bootloader/drivers/stm32h7/stm32h7_thermal.c;
 * the register code is compiled only with LAUNCHCORE_STM32H7_HW. The
 * stm32h7_external_basic template wires these to the platform_thermal_* hooks.
 *
 * Sensor   the digital temperature sensor (DTS), PCLK4 as its reference,
 *          continuous measurement, factory calibration (RM0468 "DTS"). No ADC:
 *          the ADC's reference belongs to the board.
 * Clock    step 0 = the clock the board set up; step 1 = CPU at half speed with
 *          the AHB/APB clocks unchanged: D1CPRE /1 -> /2 and HPRE /2n -> /n in
 *          one write. Only possible when the board's HPRE divides by 2 or more
 *          (the H7 Prototype: 520 MHz CPU, 260 MHz AHB); otherwise step 1 stays
 *          at full speed. PLL1, VOS, flash wait states, PLL2 and the HyperBus
 *          clocks are never touched. SystemCoreClock follows, so the DWT
 *          millisecond clock and HAL timeouts stay right.
 * Pause    WFI with interrupts masked; SysTick (unused by the bootloader)
 *          wakes the CPU once a millisecond without running a handler.
 * Power    RTC backup register LAUNCHCORE_STM32H7_THERMAL_BKP gets
 *          LAUNCHCORE_STM32H7_THERMAL_MAGIC ("THOT"), IWDG1 is started (or
 *          re-armed) at about 4 s, and the chip enters Standby. The watchdog
 *          keeps running in Standby unless the FZ_IWDG_SDBY option byte says
 *          otherwise (never changed here), so the chip starts again about every
 *          4 s, checks the temperature and goes back to Standby while it is
 *          still hot.
 */
#include <stdbool.h>
#include <stdint.h>

#ifndef LAUNCHCORE_STM32H7_THERMAL_BKP
#define LAUNCHCORE_STM32H7_THERMAL_BKP 30u /* RTC->BKP30R; the H7 Prototype's BKP31R is the memory trial */
#endif
#define LAUNCHCORE_STM32H7_THERMAL_MAGIC 0x54484F54u /* "THOT" */
/* IWDG1 for the Standby wake-up: LSI 32 kHz / 64 = 500 Hz, 2000 counts = 4 s
 * (the H7 Prototype application's own setting). */
#define LAUNCHCORE_STM32H7_THERMAL_IWDG_PR 4u
#define LAUNCHCORE_STM32H7_THERMAL_IWDG_RLR 2000u

/* Pure: tenths of a degree C from the DTS registers (the HAL's formula,
 * HAL_DTS_GetTemperature, one decimal finer), or INT16_MIN when the values
 * cannot give one (no samples, no calibration, unknown T0). smp_time is the
 * TS1_SMP_TIME field value (sampling periods), mfreq the DR TS1_MFREQ count. */
int16_t launchcore_stm32h7_dts_to_dc(uint32_t pclk_hz, uint32_t smp_time, uint32_t mfreq,
    uint32_t t0valr1, uint32_t rampvalr);

/* Pure: the D1CFGR value for clock step 0 or 1 from the board's own value. */
uint32_t launchcore_stm32h7_d1cfgr_for_step(uint32_t full_d1cfgr, uint8_t clock_step);

/* Hardware (LAUNCHCORE_STM32H7_HW). */
int16_t launchcore_stm32h7_dts_read_dc(void);
void launchcore_stm32h7_dts_stop(void);
void launchcore_stm32h7_set_clock_step(uint8_t clock_step);
void launchcore_stm32h7_pause_ms(uint32_t ms, void (*feed_watchdog)(void));
bool launchcore_stm32h7_take_thermal_marker(void);
void launchcore_stm32h7_thermal_power_down(void);
