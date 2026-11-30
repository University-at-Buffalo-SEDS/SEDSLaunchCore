/*
 * hb_port_* hooks for builds without a HyperBus controller (host builds of
 * the stm32h7_external_basic template). Reads return erased data and the ID
 * probe fails, so the storage backend reports LAUNCHCORE_STORAGE_ERR_INIT.
 */
#include "launchcore/drivers/hyperbus.h"

#include <string.h>

static bool s_mmap;

void hb_port_flash_write(uint32_t byte_addr, const uint8_t *data, uint32_t len)
{
    (void)byte_addr;
    (void)data;
    (void)len;
}

void hb_port_flash_read(uint32_t byte_addr, uint8_t *data, uint32_t len)
{
    (void)byte_addr;
    memset(data, 0xFF, len);
}

uint32_t hb_port_flash_set_latency(uint8_t tacc, uint8_t trwr, bool variable_latency)
{
    s_mmap = false;
    return ((uint32_t)trwr << 16) | ((uint32_t)tacc << 8) | (variable_latency ? 0u : 1u);
}

void hb_port_flash_enter_mmap(void) { s_mmap = true; }
void hb_port_flash_exit_mmap(void) { s_mmap = false; }
bool hb_port_flash_is_mmap(void) { return s_mmap; }

void hb_port_flash_mapped_read(uint32_t byte_offset, void *data, uint32_t len)
{
    (void)byte_offset;
    memset(data, 0xFF, len);
}

static uint32_t s_cycles;
uint32_t hb_port_cycles(void) { return s_cycles += 1000u; }
uint32_t hb_port_cycles_per_us(void) { return 1u; }
void hb_port_cycle_counter_init(void) {}

uint32_t hb_port_ram_write_register(uint32_t byte_addr, const uint8_t bytes[2], uint8_t tacc,
                                    uint8_t trwr)
{
    (void)byte_addr;
    (void)bytes;
    return ((uint32_t)trwr << 16) | ((uint32_t)tacc << 8) | 1u;
}

void hb_port_ram_enter_mmap(void) {}
void hb_port_ram_write32(uint32_t byte_offset, uint32_t value) { (void)byte_offset; (void)value; }
uint32_t hb_port_ram_read32(uint32_t byte_offset) { (void)byte_offset; return 0xFFFFFFFFu; }
void hb_port_ram_write8(uint32_t byte_offset, uint8_t value) { (void)byte_offset; (void)value; }
uint8_t hb_port_ram_read8(uint32_t byte_offset) { (void)byte_offset; return 0xFFu; }
void hb_port_ram_barrier(void) {}
