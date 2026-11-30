/*
 * hb_port_* hooks on the STM32H7 OCTOSPI (register level), upstreamed from
 * H7-Prototype Bootloader/hyperbus.c. Defaults are the H7 Prototype wiring:
 *   OCTOSPI1 (Port1) -> HyperFlash, memory mapped at 0x90000000
 *   OCTOSPI2 (Port2) -> HyperRAM,   memory mapped at 0x70000000
 * Override LAUNCHCORE_HB_FLASH_OSPI / LAUNCHCORE_HB_RAM_OSPI and the
 * *_MMAP_BASE macros for another wiring. The controller itself (clock,
 * OCTOSPIM port mapping, DCR1..4, GPIO alternate functions) is set up by the
 * board before hb_flash_probe()/hb_ram_configure() (CubeMX MX_OCTOSPIx_Init).
 *
 * HB_FASTCODE rules apply: only static inline register accesses below the
 * HB_FASTCODE entry points.
 */
#include "launchcore/drivers/hyperbus.h"

#include "stm32h7xx.h"

#include <string.h>

#ifndef LAUNCHCORE_HB_FLASH_OSPI
#define LAUNCHCORE_HB_FLASH_OSPI OCTOSPI1
#endif
#ifndef LAUNCHCORE_HB_RAM_OSPI
#define LAUNCHCORE_HB_RAM_OSPI OCTOSPI2
#endif
#ifndef LAUNCHCORE_HB_FLASH_MMAP_BASE
#define LAUNCHCORE_HB_FLASH_MMAP_BASE 0x90000000u
#endif
#ifndef LAUNCHCORE_HB_RAM_MMAP_BASE
#define LAUNCHCORE_HB_RAM_MMAP_BASE 0x70000000u
#endif

#define FLASH_OSPI LAUNCHCORE_HB_FLASH_OSPI
#define RAM_OSPI LAUNCHCORE_HB_RAM_OSPI

#define CCR_HYPERBUS (OCTOSPI_CCR_DQSE | OCTOSPI_CCR_DDTR | OCTOSPI_CCR_DMODE_2 | \
                      OCTOSPI_CCR_ADSIZE_1 | OCTOSPI_CCR_ADSIZE_0 | OCTOSPI_CCR_ADDTR | \
                      OCTOSPI_CCR_ADMODE_2)
#define WCCR_HYPERBUS (OCTOSPI_WCCR_DQSE | OCTOSPI_WCCR_DDTR | OCTOSPI_WCCR_DMODE_2 | \
                       OCTOSPI_WCCR_ADSIZE_1 | OCTOSPI_WCCR_ADSIZE_0 | OCTOSPI_WCCR_ADDTR | \
                       OCTOSPI_WCCR_ADMODE_2)
#define FMODE_WRITE 0u
#define FMODE_READ (1u << OCTOSPI_CR_FMODE_Pos)
#define FMODE_MMAP (3u << OCTOSPI_CR_FMODE_Pos)

/* ---------------------------------------------------------------- time base */

HB_FASTCODE uint32_t hb_port_cycles(void)
{
    return DWT->CYCCNT;
}

/* Read SystemCoreClock (a RAM variable) rather than calling anything. */
HB_FASTCODE uint32_t hb_port_cycles_per_us(void)
{
    return SystemCoreClock / 1000000u;
}

void hb_port_cycle_counter_init(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->LAR = 0xC5ACCE55u; /* unlock on parts that require it; ignored otherwise */
    DWT->CYCCNT = 0u;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

/* ---------------------------------------------------------------- low level */

HB_FASTCODE static void ospi_wait_idle(OCTOSPI_TypeDef *o)
{
    while ((o->SR & OCTOSPI_SR_BUSY) != 0u) {
    }
}

HB_FASTCODE static void ospi_abort(OCTOSPI_TypeDef *o)
{
    if ((o->SR & OCTOSPI_SR_BUSY) != 0u || (o->CR & OCTOSPI_CR_FMODE) == FMODE_MMAP) {
        o->CR |= OCTOSPI_CR_ABORT;
        while ((o->CR & OCTOSPI_CR_ABORT) != 0u) {
        }
    }
    ospi_wait_idle(o);
    o->FCR = OCTOSPI_FCR_CTEF | OCTOSPI_FCR_CTCF | OCTOSPI_FCR_CSMF | OCTOSPI_FCR_CTOF;
}

HB_FASTCODE static void ospi_select_space(OCTOSPI_TypeDef *o, bool register_space)
{
    uint32_t dcr1 = o->DCR1 & ~OCTOSPI_DCR1_MTYP_0;
    if (register_space) dcr1 |= OCTOSPI_DCR1_MTYP_0;
    o->DCR1 = dcr1;
}

/* One indirect write transaction of `len` bytes at byte address `addr`. */
HB_FASTCODE static void ospi_write(OCTOSPI_TypeDef *o, bool register_space, uint32_t addr,
                                          const uint8_t *data, uint32_t len)
{
    ospi_wait_idle(o);
    o->CR = (o->CR & ~OCTOSPI_CR_FMODE) | FMODE_WRITE;
    ospi_select_space(o, register_space);
    o->CCR = CCR_HYPERBUS;
    o->WCCR = WCCR_HYPERBUS;
    o->DLR = len - 1u;
    o->AR = addr;
    volatile uint8_t *dr = (volatile uint8_t *)&o->DR;
    for (uint32_t i = 0; i < len; ++i) {
        while (((o->SR & OCTOSPI_SR_FLEVEL) >> OCTOSPI_SR_FLEVEL_Pos) >= 32u) {
        }
        *dr = data[i];
    }
    while ((o->SR & OCTOSPI_SR_TCF) == 0u) {
    }
    o->FCR = OCTOSPI_FCR_CTCF;
}

HB_FASTCODE static void ospi_read(OCTOSPI_TypeDef *o, bool register_space, uint32_t addr,
                                         uint8_t *data, uint32_t len)
{
    ospi_wait_idle(o);
    o->CR = (o->CR & ~OCTOSPI_CR_FMODE) | FMODE_WRITE;
    ospi_select_space(o, register_space);
    o->CCR = CCR_HYPERBUS;
    o->WCCR = WCCR_HYPERBUS;
    o->DLR = len - 1u;
    o->CR = (o->CR & ~OCTOSPI_CR_FMODE) | FMODE_READ;
    o->AR = addr; /* starts the read */
    volatile uint8_t *dr = (volatile uint8_t *)&o->DR;
    for (uint32_t i = 0; i < len; ++i) {
        while (((o->SR & OCTOSPI_SR_FLEVEL) >> OCTOSPI_SR_FLEVEL_Pos) == 0u &&
               (o->SR & OCTOSPI_SR_TCF) == 0u) {
        }
        data[i] = *dr;
    }
    while ((o->SR & OCTOSPI_SR_TCF) == 0u) {
    }
    o->FCR = OCTOSPI_FCR_CTCF;
}

HB_FASTCODE static void ospi_enter_mmap(OCTOSPI_TypeDef *o)
{
    ospi_abort(o);
    ospi_select_space(o, false);
    o->CCR = CCR_HYPERBUS;
    o->WCCR = WCCR_HYPERBUS;
    o->CR = (o->CR & ~(OCTOSPI_CR_FMODE | OCTOSPI_CR_TCEN)) | FMODE_MMAP;
    __DSB();
    __ISB();
}

/* ---------------------------------------------------------------- HyperFlash */

HB_FASTCODE void hb_port_flash_write(uint32_t byte_addr, const uint8_t *data, uint32_t len)
{
    ospi_write(FLASH_OSPI, false, byte_addr, data, len);
}

HB_FASTCODE void hb_port_flash_read(uint32_t byte_addr, uint8_t *data, uint32_t len)
{
    ospi_read(FLASH_OSPI, false, byte_addr, data, len);
}

uint32_t hb_port_flash_set_latency(uint8_t tacc, uint8_t trwr, bool variable_latency)
{
    const uint32_t hlcr = ((uint32_t)trwr << OCTOSPI_HLCR_TRWR_Pos) |
                          ((uint32_t)tacc << OCTOSPI_HLCR_TACC_Pos) | OCTOSPI_HLCR_WZL |
                          (variable_latency ? 0u : OCTOSPI_HLCR_LM);
    ospi_abort(FLASH_OSPI);
    FLASH_OSPI->HLCR = hlcr;
    return hlcr;
}

HB_FASTCODE bool hb_port_flash_is_mmap(void)
{
    return (FLASH_OSPI->CR & OCTOSPI_CR_FMODE) == FMODE_MMAP;
}

HB_FASTCODE void hb_port_flash_exit_mmap(void)
{
    ospi_abort(FLASH_OSPI);
}

HB_FASTCODE void hb_port_flash_enter_mmap(void)
{
    ospi_enter_mmap(FLASH_OSPI);
}

void hb_port_flash_mapped_read(uint32_t byte_offset, void *data, uint32_t len)
{
    memcpy(data, (const void *)(uintptr_t)(LAUNCHCORE_HB_FLASH_MMAP_BASE + byte_offset), len);
}

/* ---------------------------------------------------------------- HyperRAM */

uint32_t hb_port_ram_write_register(uint32_t byte_addr, const uint8_t bytes[2], uint8_t tacc,
                                    uint8_t trwr)
{
    OCTOSPI_TypeDef *o = RAM_OSPI;
    const uint32_t hlcr = ((uint32_t)trwr << OCTOSPI_HLCR_TRWR_Pos) |
                          ((uint32_t)tacc << OCTOSPI_HLCR_TACC_Pos) | OCTOSPI_HLCR_LM;
    ospi_abort(o);
    /* Register writes are zero-latency on HyperRAM. */
    o->HLCR = hlcr | OCTOSPI_HLCR_WZL;
    ospi_write(o, true, byte_addr, bytes, 2u);
    ospi_abort(o);
    o->HLCR = hlcr;
    return hlcr;
}

void hb_port_ram_enter_mmap(void)
{
    ospi_enter_mmap(RAM_OSPI);
}

void hb_port_ram_write32(uint32_t byte_offset, uint32_t value)
{
    *(volatile uint32_t *)(LAUNCHCORE_HB_RAM_MMAP_BASE + byte_offset) = value;
}

uint32_t hb_port_ram_read32(uint32_t byte_offset)
{
    return *(volatile uint32_t *)(LAUNCHCORE_HB_RAM_MMAP_BASE + byte_offset);
}

void hb_port_ram_write8(uint32_t byte_offset, uint8_t value)
{
    *(volatile uint8_t *)(LAUNCHCORE_HB_RAM_MMAP_BASE + byte_offset) = value;
}

uint8_t hb_port_ram_read8(uint32_t byte_offset)
{
    return *(volatile uint8_t *)(LAUNCHCORE_HB_RAM_MMAP_BASE + byte_offset);
}

void hb_port_ram_barrier(void)
{
    __DSB();
}
