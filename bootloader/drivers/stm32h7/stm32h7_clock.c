/* STM32H7 PWR + clock bring-up (HAL); see launchcore/drivers/stm32h7_clock.h.
 * The call sequence is H7-Prototype Bootloader/platform.c platform_clock_init(). */
#include "stm32h7xx_hal.h"

#include "launchcore/drivers/stm32h7_clock.h"

launchcore_stm32h7_clock_status_t launchcore_stm32h7_clock_init(const launchcore_stm32h7_clock_config_t *cfg)
{
    RCC_OscInitTypeDef osc = {0};
    RCC_ClkInitTypeDef clk = {0};

    HAL_PWREx_ConfigSupply(cfg->supply);
    __HAL_PWR_VOLTAGESCALING_CONFIG(cfg->voltage_scale);
    while (!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY)) {
    }

    osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    osc.HSEState = cfg->hse_state;
    osc.PLL.PLLState = RCC_PLL_ON;
    osc.PLL.PLLSource = RCC_PLLSOURCE_HSE;
    osc.PLL.PLLM = cfg->pllm;
    osc.PLL.PLLN = cfg->plln;
    osc.PLL.PLLP = cfg->pllp;
    osc.PLL.PLLQ = cfg->pllq;
    osc.PLL.PLLR = cfg->pllr;
    osc.PLL.PLLRGE = cfg->pllrge;
    osc.PLL.PLLVCOSEL = cfg->pllvcosel;
    osc.PLL.PLLFRACN = cfg->pllfracn;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK) return LAUNCHCORE_STM32H7_CLOCK_ERR_OSC;

    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_PCLK1 |
                    RCC_CLOCKTYPE_PCLK2 | RCC_CLOCKTYPE_D3PCLK1 | RCC_CLOCKTYPE_D1PCLK1;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    clk.SYSCLKDivider = cfg->sysclk_div;
    clk.AHBCLKDivider = cfg->ahb_div;
    clk.APB3CLKDivider = cfg->apb3_div;
    clk.APB1CLKDivider = cfg->apb1_div;
    clk.APB2CLKDivider = cfg->apb2_div;
    clk.APB4CLKDivider = cfg->apb4_div;
    if (HAL_RCC_ClockConfig(&clk, cfg->flash_latency) != HAL_OK) return LAUNCHCORE_STM32H7_CLOCK_ERR_BUS;
    return LAUNCHCORE_STM32H7_CLOCK_OK;
}
