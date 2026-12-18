/*
 * LaunchCore platform port for the STM32H7 HyperBus template, upstreamed from
 * H7-Prototype Bootloader/platform.c.
 *
 * Register code is compiled only when LAUNCHCORE_STM32H7_HW is set (the
 * template's board_sources.cmake sets it for firmware builds given the CMSIS
 * device headers). Host builds compile the same flow against the null
 * HyperBus port and internal-flash ops, so the template keeps building and
 * its storage reports no device.
 *
 * Board-specific pieces are weak hooks (override them in the board port):
 *   launchcore_board_clock_init()            PWR/clock tree (see stm32h7_clock.h)
 *   launchcore_board_memory_reset_release()  FLASH_RESET#/RAM_RESET# (H7: PF14/PD13)
 *   launchcore_board_hyperflash_controller_init() / ..._hyperram_... (external_ram.c)
 *                                            OCTOSPI clock, OCTOSPIM port, DCRx, pins
 *   launchcore_board_recovery_requested()    recovery entry policy (H7: UART window)
 *   launchcore_board_recovery_deinit()       release the recovery transport
 *   launchcore_board_publish_boot_facts()    application hand-off (boot-info writer)
 *
 * Thermal protection (LAUNCHCORE_THERMAL=1, docs/thermal.md): the platform_thermal_*
 * hooks below use the STM32H7 DTS, the half-speed CPU step and Standby
 * (launchcore/drivers/stm32h7_thermal.h); they are weak, so a board can
 * replace any of them. platform_feed_watchdog() runs the governor, so it keeps
 * working through long erase, write and recovery work.
 */
#include "board_config.h"
#include "launchcore/drivers/app_vector.h"
#include "launchcore/drivers/cortex_m7_cache.h"
#include "launchcore/drivers/cortex_m_dwt.h"
#include "launchcore/drivers/hyperbus.h"
#include "launchcore/drivers/hyperbus_boot_facts.h"
#include "launchcore/config.h"
#include "launchcore/platform.h"
#include "launchcore/storage.h"
#if LAUNCHCORE_THERMAL
#include "launchcore/drivers/cortex_m_dwt.h"
#include "launchcore/drivers/stm32h7_thermal.h"
#include "launchcore/thermal.h"
#endif

#if defined(LAUNCHCORE_STM32H7_HW) && LAUNCHCORE_STM32H7_HW
#if LAUNCHCORE_BOOTLOADER_COPIES
#include "launchcore/bootloader_copies.h"
#else
#include "launchcore/drivers/stm32h7_selfupdate.h"
#endif
#include "stm32h7xx.h"
#define H7_HW 1
#else
#define H7_HW 0
#endif

extern const launchcore_storage_driver_t launchcore_board_storage_driver;
bool launchcore_template_hyperram_init(void);

/* Until the CMSIS system file (system_stm32h7xx.c) is linked: HSI 64 MHz. */
__attribute__((weak)) uint32_t SystemCoreClock = 64000000u;

static uint32_t s_reset_reason;

/* ------------------------------------------------------------------ board hooks */

__attribute__((weak)) void launchcore_board_clock_init(void)
{
    /* Stay on HSI: HyperBus timing is in clocks, so it still works slowly.
     * The H7 Prototype calls launchcore_stm32h7_clock_init() with
     * LAUNCHCORE_STM32H7_CLOCK_H7_PROTOTYPE here. */
}

__attribute__((weak)) void launchcore_board_memory_reset_release(void)
{
#if H7_HW
    /* H7 Prototype: FLASH_RESET# (PF14) and RAM_RESET# (PD13) have no external
     * pull-ups: drive them high (push-pull, no pull, low speed) before talking
     * to either device. */
    RCC->AHB4ENR |= RCC_AHB4ENR_GPIOFEN | RCC_AHB4ENR_GPIODEN;
    (void)RCC->AHB4ENR;
    GPIOF->BSRR = 1u << 14;
    GPIOD->BSRR = 1u << 13;
    GPIOF->OSPEEDR &= ~(3u << (14u * 2u));
    GPIOD->OSPEEDR &= ~(3u << (13u * 2u));
    GPIOF->OTYPER &= ~(1u << 14);
    GPIOD->OTYPER &= ~(1u << 13);
    GPIOF->PUPDR &= ~(3u << (14u * 2u));
    GPIOD->PUPDR &= ~(3u << (13u * 2u));
    GPIOF->MODER = (GPIOF->MODER & ~(3u << (14u * 2u))) | (1u << (14u * 2u));
    GPIOD->MODER = (GPIOD->MODER & ~(3u << (13u * 2u))) | (1u << (13u * 2u));
#endif
}

__attribute__((weak)) bool launchcore_board_hyperflash_controller_init(void)
{
    /* H7 Prototype: CubeMX MX_OCTOSPI1_Init() (OCTOSPI1/Port1, HyperBus, 52 MHz). */
    return false;
}

__attribute__((weak)) bool launchcore_board_recovery_requested(void)
{
    return false;
}

__attribute__((weak)) void launchcore_board_recovery_deinit(void) {}

__attribute__((weak)) void launchcore_board_publish_boot_facts(const launchcore_hyperbus_boot_facts_t *facts)
{
    (void)facts;
}

#if LAUNCHCORE_BOOT_INFO_ENABLE && LAUNCHCORE_BOOT_INFO_PLATFORM_HOOK
#include "launchcore/boot_info.h"

/* board_tag of the HyperBus facts carried in boot-info board_data ("H7HB"). */
#define LAUNCHCORE_H7_BOOT_INFO_TAG 0x42483748u
_Static_assert(sizeof(launchcore_hyperbus_boot_facts_t) <= LAUNCHCORE_BOOT_INFO_BOARD_DATA_SIZE,
               "HyperBus boot facts must fit the boot-info board area");

/* Boot-info hand-off (replaces the H7 prototype's DTCM mailbox): external
 * memory status in ext_mem_flags and the probed HyperBus settings as board
 * data, for the application's hb_flash_adopt(). */
void platform_boot_info_fill(launchcore_boot_info_t *info)
{
    launchcore_hyperbus_boot_facts_t facts;
    launchcore_hyperbus_collect_facts(&facts, s_reset_reason);
    info->ext_mem_flags = (g_hb_ram.ok ? LAUNCHCORE_BOOT_INFO_EXT_RAM_OK : 0u) |
                          (g_hb_flash.probed ? LAUNCHCORE_BOOT_INFO_EXT_FLASH_OK : 0u);
    (void)launchcore_boot_info_set_board_data(info, LAUNCHCORE_H7_BOOT_INFO_TAG, &facts, sizeof(facts));
}
#endif

void launchcore_template_feed_watchdog(void)
{
    platform_feed_watchdog();
}

static void feed_iwdg(void)
{
#if H7_HW
    /* Harmless when IWDG1 has never been started (the application starts it). */
    IWDG1->KR = 0xAAAAu;
#endif
}

/* ------------------------------------------------------------------ thermal */
#if LAUNCHCORE_THERMAL
__attribute__((weak)) int16_t platform_thermal_read_dc(void)
{
#if H7_HW
    return launchcore_stm32h7_dts_read_dc();
#else
    return LAUNCHCORE_THERMAL_UNREADABLE;
#endif
}

__attribute__((weak)) void platform_thermal_set_clock_step(uint8_t clock_step)
{
#if H7_HW
    launchcore_stm32h7_set_clock_step(clock_step);
#else
    (void)clock_step;
#endif
}

/* The DWT cycle counter stops while the CPU sleeps in WFI: add the time slept.
 * (With a debugger keeping the clock on in sleep, or another interrupt pending,
 * this counts a little ahead: readings then only come earlier. A board that
 * overrides one of these two hooks overrides both.) */
static uint32_t s_thermal_slept_ms;

__attribute__((weak)) void platform_thermal_pause_ms(uint32_t ms)
{
#if H7_HW
    launchcore_stm32h7_pause_ms(ms, feed_iwdg);
    s_thermal_slept_ms += ms;
#else
    (void)ms;
#endif
}

__attribute__((weak)) uint32_t platform_thermal_millis(void)
{
    return launchcore_dwt_millis(SystemCoreClock) + s_thermal_slept_ms;
}

__attribute__((weak)) void platform_thermal_power_down(void)
{
#if H7_HW
    launchcore_stm32h7_thermal_power_down();
#endif
}

__attribute__((weak)) bool platform_thermal_take_shutdown_marker(void)
{
#if H7_HW
    return launchcore_stm32h7_take_thermal_marker();
#else
    return false;
#endif
}
#endif

/* ------------------------------------------------------------------ hooks */

void platform_early_init(void)
{
    platform_feed_watchdog();
    launchcore_dwt_init(); /* HyperBus timeouts and the millisecond tick */
#if H7_HW
    s_reset_reason = RCC->RSR;
#endif
    launchcore_storage_set_driver(&launchcore_board_storage_driver);
}

void platform_clock_init(void)
{
    launchcore_board_clock_init();
}

void platform_external_ram_init(void)
{
    launchcore_board_memory_reset_release();
    /* tRH: both parts need well under 1 ms after RESET# rises. */
    launchcore_dwt_delay_ms(2u, SystemCoreClock);
    (void)launchcore_template_hyperram_init();
}

void platform_external_flash_init(void)
{
    static const hb_flash_params_t params = HB_FLASH_PARAMS_S26HL512T;
    if (!launchcore_board_hyperflash_controller_init()) return;
    if (hb_flash_probe(&params) == HB_OK) hb_flash_enter_mmap();
}

void platform_deinit_before_jump(void)
{
    platform_feed_watchdog();
#if LAUNCHCORE_THERMAL && H7_HW
    launchcore_stm32h7_dts_stop(); /* as after reset, for the application's own setup */
#endif
    launchcore_board_recovery_deinit();
    if (g_hb_ram.ok) hb_ram_enter_mmap();
    if (g_hb_flash.probed) hb_flash_enter_mmap();
    launchcore_hyperbus_boot_facts_t facts;
    launchcore_hyperbus_collect_facts(&facts, s_reset_reason);
    launchcore_board_publish_boot_facts(&facts);
    launchcore_cortex_m7_prepare_jump();
}

void platform_system_reset(void)
{
#if H7_HW
    NVIC_SystemReset();
#endif
    for (;;) {
    }
}

uint32_t platform_get_reset_reason(void)
{
    return s_reset_reason;
}

void platform_feed_watchdog(void)
{
    feed_iwdg();
#if LAUNCHCORE_THERMAL
    launchcore_thermal_boot_poll();
#endif
}

static const launchcore_app_slot_t s_slots[] = {
    {BOARD_VECTOR_TABLE, BOARD_SLOT_A_BASE, BOARD_SLOT_A_SIZE},
    {BOARD_SLOT_B_VECTOR_TABLE, BOARD_SLOT_B_BASE, BOARD_SLOT_B_SIZE},
};

static const launchcore_region_t s_app_stack[] = {
    {BOARD_DTCM_BASE, BOARD_DTCM_SIZE},
    {LAUNCHCORE_INTERNAL_SRAM_BASE, LAUNCHCORE_INTERNAL_SRAM_SIZE},
};

bool platform_validate_app_vector(uint32_t vector_table_addr, uint32_t stack_pointer, uint32_t reset_handler)
{
    return launchcore_app_vector_ok(s_slots, 2u, s_app_stack, 2u, vector_table_addr, stack_pointer,
                                    reset_handler);
}

bool platform_recovery_requested(void)
{
    return launchcore_board_recovery_requested();
}

/* ------------------------------------------------------------------ device UID */
#include "launchcore/provision.h"

/* The 96-bit STM32H7 unique id (RM0468 61.1), zero padded: LCRP CAPS reports
 * it and provisioning blobs can be bound to it. */
bool launchcore_platform_device_uid(uint8_t uid[LAUNCHCORE_PROVISION_UID_SIZE])
{
#if H7_HW
    const volatile uint8_t *src = (const volatile uint8_t *)UID_BASE;
    for (unsigned int i = 0u; i < LAUNCHCORE_PROVISION_UID_SIZE; ++i) uid[i] = i < 12u ? src[i] : 0u;
    return true;
#else
    (void)uid;
    return false;
#endif
}

/* ------------------------------------------------------------------ bootloader self-update */
/* Bundle signatures are checked by the core (launchcore_bootloader_authenticate,
 * Ed25519 with the keys built into this bootloader) before this runs. */

bool platform_flash_bootloader_image(uint32_t source_addr, uint32_t image_size)
{
#if H7_HW && LAUNCHCORE_BOOTLOADER_COPIES
    /* Nothing to rewrite: it is in the other copy already. Start that once; the
     * first stage comes back to this one unless the application confirms it. */
    if (!launchcore_bootloader_copy_request_trial(source_addr, image_size)) return false;
    NVIC_SystemReset();
    return true;
#elif H7_HW
    /* Staging and sector 0 share the single flash bank: the image is copied to
     * RAM and sector 0 is rewritten from RAM with interrupts masked. */
    static uint32_t s_new_bootloader[LAUNCHCORE_BOOTLOADER_SIZE / 4u] __attribute__((aligned(32)));
    static const launchcore_region_t boot_stack[] = {
        {LAUNCHCORE_INTERNAL_SRAM_BASE, LAUNCHCORE_INTERNAL_SRAM_SIZE},
    };
    const launchcore_stm32h7_selfupdate_config_t cfg = {
        .staging = {BOARD_BOOTLOADER_STAGING_BASE, BOARD_BOOTLOADER_STAGING_SIZE},
        .bootloader = {LAUNCHCORE_INTERNAL_FLASH_BASE, LAUNCHCORE_BOOTLOADER_SIZE},
        .stack = boot_stack,
        .stack_count = 1u,
        .buffer = s_new_bootloader,
        .attempts = 3u,
    };
    return launchcore_stm32h7_flash_bootloader_image(&cfg, source_addr, image_size);
#else
    (void)source_addr;
    (void)image_size;
    return false;
#endif
}
