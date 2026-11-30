#pragma once
/*
 * What the bootloader learned about the external HyperBus memories, for the
 * application hand-off. A boot-info writer (or the board) implements
 * launchcore_board_publish_boot_facts(); the stm32h7_external_basic template
 * calls it from platform_deinit_before_jump() after both memories are back in
 * memory-mapped mode and before the caches are turned off. The application
 * restores the flash driver with hb_flash_adopt(..., flash_cmd_lo_index,
 * flash_read_lo_index, flash_variable_latency, flash_hlcr).
 */
#include "launchcore/drivers/hyperbus.h"

#define LAUNCHCORE_BOOT_FACT_HYPERRAM_OK   0x1u
#define LAUNCHCORE_BOOT_FACT_HYPERFLASH_OK 0x2u

typedef struct {
    uint32_t flags;           /* LAUNCHCORE_BOOT_FACT_* */
    uint32_t reset_reason;    /* raw reset-cause register (RCC->RSR on the H7) */
    uint32_t flash_hlcr;      /* controller latency configuration that probed OK */
    uint32_t ram_hlcr;
    uint16_t flash_id[3];
    uint16_t ram_cr0;
    uint8_t flash_cmd_lo_index;
    uint8_t flash_read_lo_index;
    uint8_t flash_variable_latency;
    uint8_t ram_cmd_lo_index;
} launchcore_hyperbus_boot_facts_t;

static inline void launchcore_hyperbus_collect_facts(launchcore_hyperbus_boot_facts_t *f,
                                                     uint32_t reset_reason)
{
    f->flags = (g_hb_ram.ok ? LAUNCHCORE_BOOT_FACT_HYPERRAM_OK : 0u) |
               (g_hb_flash.probed ? LAUNCHCORE_BOOT_FACT_HYPERFLASH_OK : 0u);
    f->reset_reason = reset_reason;
    f->flash_hlcr = g_hb_flash.hlcr;
    f->ram_hlcr = g_hb_ram.hlcr;
    f->flash_id[0] = g_hb_flash.id[0];
    f->flash_id[1] = g_hb_flash.id[1];
    f->flash_id[2] = g_hb_flash.id[2];
    f->ram_cr0 = g_hb_ram.cr0;
    f->flash_cmd_lo_index = g_hb_flash.cmd_lo_index;
    f->flash_read_lo_index = g_hb_flash.read_lo_index;
    f->flash_variable_latency = g_hb_flash.variable_latency ? 1u : 0u;
    f->ram_cmd_lo_index = g_hb_ram.cmd_lo_index;
}

/* Hook for the boot-info writer; the template provides a weak no-op. */
void launchcore_board_publish_boot_facts(const launchcore_hyperbus_boot_facts_t *facts);
