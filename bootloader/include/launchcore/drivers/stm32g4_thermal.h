#pragma once
/*
 * STM32G4 pieces for bootloader thermal protection (launchcore/thermal.h,
 * docs/thermal.md). Implementation: bootloader/drivers/stm32g4/stm32g4_thermal.c;
 * the register code is compiled only with LAUNCHCORE_STM32G4_HW. A board wires
 * these to the platform_thermal_* hooks in its own platform.c (docs/thermal.md
 * shows how).
 *
 * Sensor   ADC1 with the internal temperature sensor (channel 16) and VREFINT
 *          (channel 18), 12 bits, 640.5-cycle sampling at HCLK/4 (synchronous
 *          clock, so the RCC ADC12SEL kernel clock is not needed), factory
 *          calibration TS_CAL1 (30 C), TS_CAL2 (130 C) and VREFINT_CAL, all
 *          taken at VDDA = 3.0 V (RM0440 ADC chapter, temperature sensor
 *          and VREFINT sections; datasheet tables "Temperature sensor
 *          calibration values" and "Internal voltage reference calibration
 *          values"). VREFINT measures the real VDDA, so the reading does not
 *          depend on the board's supply. VREFBUF is never used or enabled.
 *          launchcore_stm32g4_adc_stop() puts ADC1/ADC2 and their common
 *          registers (CCR VSENSESEL/VREFEN, CKMODE) back to reset state and
 *          turns the ADC12 clock off again, for the application's own ADC setup.
 * Clock    none: LAUNCHCORE_THERMAL_CLOCK_STEPS = 1. Changing HCLK on the G4
 *          also changes the UART/FDCAN kernel clocks the bootloader may use for
 *          recovery, so the G4 slows down with the three pause steps only.
 * Pause    WFI with interrupts masked; SysTick (unused by the bootloader)
 *          wakes the CPU once a millisecond without running a handler.
 * Power    TAMP backup register LAUNCHCORE_STM32G4_THERMAL_BKP gets
 *          LAUNCHCORE_STM32G4_THERMAL_MAGIC ("THOT"), the IWDG is started (or
 *          re-armed) at about 4 s, and the chip enters Standby. The IWDG keeps
 *          running in Standby unless the IWDG_STDBY option bit is cleared
 *          (never changed here) and an IWDG reset is a Standby exit (RM0440
 *          PWR "Standby mode"; IWDG in low-power modes), so the chip starts
 *          again about every 4 s, checks the temperature and goes back to
 *          Standby while it is still hot.
 *          Shutdown is not used: the LSI, and so the IWDG, stops there.
 */
#include <stdbool.h>
#include <stdint.h>

/* TAMP->BKP23R: the SEDS G4 applications own BKP24R..BKP31R (launch and abort
 * latches); LaunchCore uses no other backup register on the G4. */
#ifndef LAUNCHCORE_STM32G4_THERMAL_BKP
#define LAUNCHCORE_STM32G4_THERMAL_BKP 23u
#endif
#define LAUNCHCORE_STM32G4_THERMAL_MAGIC 0x54484F54u /* "THOT", as on the H7 */
/* IWDG for the Standby wake-up: LSI 32 kHz / 64 = 500 Hz, 2000 counts = 4 s. */
#define LAUNCHCORE_STM32G4_THERMAL_IWDG_PR 4u
#define LAUNCHCORE_STM32G4_THERMAL_IWDG_RLR 2000u
/* Calibration temperatures of TS_CAL1/TS_CAL2 on every STM32G4 (RM0440,
 * datasheet; TEMPSENSOR_CAL1_TEMP/TEMPSENSOR_CAL2_TEMP in the LL header). */
#define LAUNCHCORE_STM32G4_TS_CAL1_DC 300
#define LAUNCHCORE_STM32G4_TS_CAL2_DC 1300
/* Factory values in system memory, 16-bit (12-bit data), the same on every
 * STM32G4 (datasheet; TEMPSENSOR_CAL1_ADDR, TEMPSENSOR_CAL2_ADDR and
 * VREFINT_CAL_ADDR in stm32g4xx_ll_adc.h). */
#define LAUNCHCORE_STM32G4_TS_CAL1_ADDR 0x1FFF75A8u
#define LAUNCHCORE_STM32G4_TS_CAL2_ADDR 0x1FFF75CAu
#define LAUNCHCORE_STM32G4_VREFINT_CAL_ADDR 0x1FFF75AAu

/* Pure: tenths of a degree C from a 12-bit temperature sensor and VREFINT
 * conversion and the factory values, or INT16_MIN when they cannot give one
 * (erased or crossed calibration, VREFINT reading out of range, a result
 * that is not a chip temperature). RM0440 "Temperature sensor":
 *   T = 30 + (130 - 30) * (TS * VREFINT_CAL / VREFINT - TS_CAL1) / (TS_CAL2 - TS_CAL1)
 * (TS * VREFINT_CAL / VREFINT is the reading at the calibration VDDA of
 * 3.0 V). 32-bit arithmetic only. */
int16_t launchcore_stm32g4_ts_to_dc(uint32_t ts_raw, uint32_t vrefint_raw, uint32_t ts_cal1,
    uint32_t ts_cal2, uint32_t vrefint_cal);

/* Hardware (LAUNCHCORE_STM32G4_HW). */
/* Starts ADC1 on first use (regulator, calibration, internal channels) and
 * keeps it on; INT16_MIN when the ADC does not answer in time. */
int16_t launchcore_stm32g4_adc_read_dc(void);
/* ADC12 back to reset state, clock off. Call from platform_deinit_before_jump(). */
void launchcore_stm32g4_adc_stop(void);
void launchcore_stm32g4_pause_ms(uint32_t ms, void (*feed_watchdog)(void));
/* Reads and clears the marker; leaves the PWR/RTC APB clocks and DBP as found. */
bool launchcore_stm32g4_take_thermal_marker(void);
void launchcore_stm32g4_thermal_power_down(void);
