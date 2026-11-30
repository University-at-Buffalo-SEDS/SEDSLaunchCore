#pragma once
/*
 * DWT cycle-counter time base for bootloaders that run without SysTick
 * (generic Cortex-M3/M4/M7/M33 with the DWT unit). Upstreamed from
 * H7-Prototype Bootloader/platform.c (HAL_GetTick) and hyperbus.c
 * (hb_cycle_counter_init). Implementation: bootloader/drivers/cortex_m/dwt_tick.c.
 *
 * Define LAUNCHCORE_DWT_HAL_HEADER (e.g. '"stm32h7xx_hal.h"') when building
 * dwt_tick.c to also get HAL_GetTick()/HAL_InitTick() overrides driven by
 * SystemCoreClock, exactly as the H7 bootloader had them.
 */
#include <stdint.h>

typedef struct {
    uint64_t accum; /* cycles since start */
    uint32_t last;  /* last counter sample */
} launchcore_dwt_tick_t;

/* Accumulate the wrapped 32-bit counter and return whole milliseconds at
 * core_hz (64 MHz is assumed while core_hz < 1 kHz, e.g. not yet known). */
uint32_t launchcore_dwt_tick_update(launchcore_dwt_tick_t *t, uint32_t now, uint32_t core_hz);

/* Hardware (no-ops returning 0 on non-ARM builds). */
void launchcore_dwt_init(void);
uint32_t launchcore_dwt_cycles(void);
uint32_t launchcore_dwt_millis(uint32_t core_hz);
void launchcore_dwt_delay_ms(uint32_t ms, uint32_t core_hz);
