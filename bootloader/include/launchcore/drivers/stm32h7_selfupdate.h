#pragma once
/*
 * STM32H7 single-bank bootloader self-update (register level), the
 * hardware half of launchcore/drivers/selfupdate.h. Implementation:
 * bootloader/drivers/stm32h7/stm32h7_selfupdate.c (needs the CMSIS device
 * header). Call it from platform_flash_bootloader_image().
 */
#include "launchcore/drivers/selfupdate.h"

typedef struct {
    launchcore_region_t staging;      /* e.g. {0x080A0000, 0x20000} */
    launchcore_region_t bootloader;   /* e.g. {0x08000000, 0x20000}: sector-aligned */
    const launchcore_region_t *stack; /* new bootloader's initial SP range(s) */
    uint32_t stack_count;
    uint32_t *buffer;                 /* RAM, bootloader.size bytes, 32-byte aligned */
    uint32_t attempts;                /* erase+program passes (0/1 = once, as H7) */
} launchcore_stm32h7_selfupdate_config_t;

/* Returns false (flash untouched) if the staged image fails the pre-erase
 * checks. Otherwise erases and reprograms the bootloader from RAM with
 * interrupts masked and resets; it does not return. */
bool launchcore_stm32h7_flash_bootloader_image(const launchcore_stm32h7_selfupdate_config_t *cfg,
                                               uint32_t source_addr, uint32_t image_size);
