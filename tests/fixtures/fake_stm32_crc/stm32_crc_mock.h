#pragma once
/*
 * Register-level host model of the STM32 CRC unit (G4/H5/H7/U5 share it:
 * RM0440, RM0481, RM0468, RM0456 "CRC calculation unit"), standing in for the
 * CMSIS device header when compiling bootloader/src/crc32_stm32.c with
 * LAUNCHCORE_STM32_DEVICE_HEADER="stm32_crc_mock.h".
 *
 * Modelled behaviour:
 *  - CRC_DR accepts 32-bit and 8-bit (and 16-bit) writes. The written data are
 *    first bit-reversed per CR.REV_IN (00 none, 01 by byte, 10 by half-word,
 *    11 by word), then shifted into the CRC register most significant bit
 *    first with the CR.POLYSIZE polynomial (00: 32, 01: 16, 10: 8, 11: 7 bit)
 *    held in CRC_POL.
 *  - Reading CRC_DR returns the register, bit-reversed when CR.REV_OUT is set.
 *  - Writing CR with RESET loads CRC_INIT into the register; RESET reads back 0.
 *    Writing CRC_INIT alone does not change the register.
 *  - Reset values: POL 0x04C11DB7, INIT 0xFFFFFFFF, CR 0, register 0xFFFFFFFF.
 *  - Register accesses while the RCC clock bit is clear, or (when
 *    fake_crc.require_lock is set) outside launchcore_crc32_lock(), are counted
 *    as errors. 8-bit writes with REV_IN = 1x and 16-bit writes with REV_IN = 11
 *    (reversal wider than the write; behaviour not documented) are counted too.
 *
 * FAKE_CRC_H7=1 places the clock bit in RCC->AHB4ENR as on the STM32H7;
 * otherwise in RCC->AHB1ENR (G4/H5/U5).
 */
#include <stdbool.h>
#include <stdint.h>

#define CRC_CR_RESET 0x00000001u
#define CRC_CR_POLYSIZE 0x00000018u
#define CRC_CR_POLYSIZE_0 0x00000008u
#define CRC_CR_POLYSIZE_1 0x00000010u
#define CRC_CR_REV_IN 0x00000060u
#define CRC_CR_REV_IN_0 0x00000020u
#define CRC_CR_REV_IN_1 0x00000040u
#define CRC_CR_REV_OUT 0x00000080u
#define CRC_POL_POL 0xFFFFFFFFu

typedef struct {
    volatile uint32_t AHB1ENR;
    volatile uint32_t AHB4ENR;
} fake_rcc_t;
extern fake_rcc_t fake_rcc;
#define RCC (&fake_rcc)
#if FAKE_CRC_H7
#define RCC_AHB4ENR_CRCEN 0x00080000u
#define FAKE_CRC_CLOCK_ON() ((fake_rcc.AHB4ENR & RCC_AHB4ENR_CRCEN) != 0u)
#else
#define RCC_AHB1ENR_CRCEN 0x00001000u
#define FAKE_CRC_CLOCK_ON() ((fake_rcc.AHB1ENR & RCC_AHB1ENR_CRCEN) != 0u)
#endif

typedef struct {
    /* unit state */
    uint32_t reg;
    uint32_t cr;
    uint32_t init;
    uint32_t pol;
    /* fault injection: a broken unit (XORed into every DR read) */
    uint32_t fault_xor;
    /* checks */
    bool require_lock;
    uint32_t lock_depth;
    uint32_t errors_no_clock;
    uint32_t errors_unlocked;
    uint32_t errors_undocumented;
    /* counters */
    uint32_t writes8;
    uint32_t writes16;
    uint32_t writes32;
    uint32_t resets;
    uint32_t locks;
    bool primask; /* modelled PRIMASK: true = interrupts masked */
} fake_crc_t;
extern fake_crc_t fake_crc;

void fake_crc_power_on_reset(void);
uint32_t fake_crc_dr_read(void);
void fake_crc_dr_write(uint32_t value, unsigned width);
uint32_t fake_crc_cr_read(void);
void fake_crc_cr_write(uint32_t value);
uint32_t fake_crc_init_read(void);
void fake_crc_init_write(uint32_t value);
uint32_t fake_crc_pol_read(void);
void fake_crc_pol_write(uint32_t value);
uint32_t fake_crc_rbit(uint32_t value);

#define LAUNCHCORE_CRC32_STM32_ACCESSORS 1
#define LC_CRC_DR_READ() fake_crc_dr_read()
#define LC_CRC_DR_WRITE32(v) fake_crc_dr_write((uint32_t)(v), 32u)
#define LC_CRC_DR_WRITE8(v) fake_crc_dr_write((uint8_t)(v), 8u)
#define LC_CRC_CR_READ() fake_crc_cr_read()
#define LC_CRC_CR_WRITE(v) fake_crc_cr_write(v)
#define LC_CRC_INIT_READ() fake_crc_init_read()
#define LC_CRC_INIT_WRITE(v) fake_crc_init_write(v)
#define LC_CRC_POL_READ() fake_crc_pol_read()
#define LC_CRC_POL_WRITE(v) fake_crc_pol_write(v)

/* CMSIS core intrinsics the backend uses. */
uint32_t __get_PRIMASK(void);
void __set_PRIMASK(uint32_t value);
void __disable_irq(void);
#define __RBIT(v) fake_crc_rbit(v)
