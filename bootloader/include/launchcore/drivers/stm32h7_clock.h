#pragma once
/*
 * Optional STM32H7 power + clock bring-up for the bootloader, exactly as
 * H7-Prototype Bootloader/platform.c platform_clock_init() does it (direct
 * SMPS, VOS0, HSE bypass -> PLL1 -> 520 MHz SYSCLK, HCLK 260 MHz, all APB /2,
 * 3 flash wait states). Uses the ST HAL (RCC, PWR): build
 * bootloader/drivers/stm32h7/stm32h7_clock.c only in boards that link the HAL.
 *
 * The values are board specific (HSE frequency and mode, supply wiring); the
 * H7 Prototype ones (25 MHz HSE bypass) are LAUNCHCORE_STM32H7_CLOCK_H7_PROTOTYPE,
 * which needs stm32h7xx_hal.h included first. Keep them identical to the
 * application's SystemClock_Config() so the application can re-run it while
 * executing in place.
 */
#include <stdint.h>

typedef struct {
    uint32_t supply;          /* HAL_PWREx_ConfigSupply() argument */
    uint32_t voltage_scale;   /* PWR_REGULATOR_VOLTAGE_SCALEx */
    uint32_t hse_state;       /* RCC_HSE_ON / RCC_HSE_BYPASS */
    uint32_t pllm, plln, pllp, pllq, pllr;
    uint32_t pllrge, pllvcosel, pllfracn;
    uint32_t sysclk_div, ahb_div, apb3_div, apb1_div, apb2_div, apb4_div;
    uint32_t flash_latency;   /* FLASH_LATENCY_x */
} launchcore_stm32h7_clock_config_t;

#define LAUNCHCORE_STM32H7_CLOCK_H7_PROTOTYPE                                            \
    {                                                                                    \
        .supply = PWR_DIRECT_SMPS_SUPPLY, .voltage_scale = PWR_REGULATOR_VOLTAGE_SCALE0, \
        .hse_state = RCC_HSE_BYPASS, .pllm = 5u, .plln = 104u, .pllp = 1u, .pllq = 4u,    \
        .pllr = 2u, .pllrge = RCC_PLL1VCIRANGE_2, .pllvcosel = RCC_PLL1VCOWIDE,           \
        .pllfracn = 0u, .sysclk_div = RCC_SYSCLK_DIV1, .ahb_div = RCC_HCLK_DIV2,          \
        .apb3_div = RCC_APB3_DIV2, .apb1_div = RCC_APB1_DIV2, .apb2_div = RCC_APB2_DIV2,  \
        .apb4_div = RCC_APB4_DIV2, .flash_latency = FLASH_LATENCY_3,                     \
    }

typedef enum {
    LAUNCHCORE_STM32H7_CLOCK_OK = 0,
    LAUNCHCORE_STM32H7_CLOCK_ERR_OSC, /* PLL/HSE failed: still on HSI (HyperBus timing
                                         is in clocks, so it works, slowly) */
    LAUNCHCORE_STM32H7_CLOCK_ERR_BUS, /* bus clock switch failed */
} launchcore_stm32h7_clock_status_t;

launchcore_stm32h7_clock_status_t launchcore_stm32h7_clock_init(const launchcore_stm32h7_clock_config_t *cfg);
