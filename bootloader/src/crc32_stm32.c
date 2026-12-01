/*
 * launchcore_crc32_* on the STM32 CRC unit.
 *
 * Opt-in replacement for crc32.c (link exactly one of the two), register
 * level: it needs only the CMSIS device header, not the HAL. The header is
 * found by family (stm32g4xx.h, stm32h5xx.h, stm32h7xx.h, stm32u5xx.h; the
 * part macro such as STM32H735xx must be defined) or named with
 * LAUNCHCORE_STM32_DEVICE_HEADER. Any STM32 whose CRC unit has a programmable
 * polynomial and input/output reversal (CRC_POL, CRC_CR_REV_IN/REV_OUT) works;
 * G4, H5, H7 and U5 share the same unit.
 *
 * Configuration for zlib's CRC-32: POL = 0x04C11DB7, 32-bit polynomial,
 * REV_OUT = 1, and REV_IN = 11 (bit reversal by word) for 32-bit writes of
 * little-endian words or REV_IN = 01 (by byte) for 8-bit writes, so every
 * byte enters least significant bit first. The data register then reads the
 * reflected CRC register, which is zlib's running value before the final
 * inversion. Calls resume from a previous result by loading
 * INIT = bit-reverse(~crc) and setting CR.RESET, so nothing is kept in the
 * unit between calls. Unaligned starts and ends go through byte writes.
 *
 * Ownership: see launchcore/crc32_stm32.h. Each window of at most
 * LAUNCHCORE_CRC32_STM32_CHUNK bytes runs between launchcore_crc32_lock() and
 * launchcore_crc32_unlock() and saves and restores the unit's state and
 * clock enable bit.
 *
 * Self-test: before the first use, and whenever launchcore_crc32_self_test()
 * is called, the unit is compared with the software CRC-32 on known answers,
 * every alignment and split inputs. A unit that disagrees is not used again
 * (until a later self-test passes): the software CRC-32 takes over.
 */
#include "launchcore/config.h"
#include "launchcore/crc32_stm32.h"
#include "launchcore/image.h"

#include "crc32_software.h"

#include <stdbool.h>
#include <string.h>

#if defined(LAUNCHCORE_STM32_DEVICE_HEADER)
#include LAUNCHCORE_STM32_DEVICE_HEADER
#elif defined(__has_include)
#if __has_include("stm32h7xx.h")
#include "stm32h7xx.h"
#elif __has_include("stm32h5xx.h")
#include "stm32h5xx.h"
#elif __has_include("stm32u5xx.h")
#include "stm32u5xx.h"
#elif __has_include("stm32g4xx.h")
#include "stm32g4xx.h"
#else
#error "crc32_stm32.c: no STM32 CMSIS device header on the include path; define LAUNCHCORE_STM32_DEVICE_HEADER"
#endif
#else
#error "crc32_stm32.c: define LAUNCHCORE_STM32_DEVICE_HEADER (compiler lacks __has_include)"
#endif

#if !defined(CRC_CR_REV_IN) || !defined(CRC_CR_REV_IN_0) || !defined(CRC_CR_REV_OUT) || !defined(CRC_CR_RESET)
#error "crc32_stm32.c: this part's CRC unit has no input/output reversal; use crc32.c"
#endif

/* Register accessors; a host model (tests/fixtures/fake_stm32_crc) replaces
 * them by defining LAUNCHCORE_CRC32_STM32_ACCESSORS. */
#ifndef LAUNCHCORE_CRC32_STM32_ACCESSORS
#if !defined(CRC) || !defined(CRC_POL_POL)
#error "crc32_stm32.c: this part has no CRC unit with a programmable polynomial; use crc32.c"
#endif
#define LC_CRC_DR_READ() (CRC->DR)
#define LC_CRC_DR_WRITE32(v) (CRC->DR = (v))
#define LC_CRC_DR_WRITE8(v) (*(volatile uint8_t *)&CRC->DR = (uint8_t)(v))
#define LC_CRC_CR_READ() (CRC->CR)
#define LC_CRC_CR_WRITE(v) (CRC->CR = (v))
#define LC_CRC_INIT_READ() (CRC->INIT)
#define LC_CRC_INIT_WRITE(v) (CRC->INIT = (v))
#define LC_CRC_POL_READ() (CRC->POL)
#define LC_CRC_POL_WRITE(v) (CRC->POL = (v))
#endif

/* Clock enable bit of the CRC unit. */
#if defined(RCC_AHB4ENR_CRCEN) /* STM32H7 (D3 domain) */
#define LC_CRC_CLOCK_REG (RCC->AHB4ENR)
#define LC_CRC_CLOCK_BIT RCC_AHB4ENR_CRCEN
#elif defined(RCC_AHB1ENR_CRCEN) /* STM32G4, H5, U5, L4, F7 */
#define LC_CRC_CLOCK_REG (RCC->AHB1ENR)
#define LC_CRC_CLOCK_BIT RCC_AHB1ENR_CRCEN
#elif defined(RCC_AHBENR_CRCEN) /* STM32G0, F0, F3 */
#define LC_CRC_CLOCK_REG (RCC->AHBENR)
#define LC_CRC_CLOCK_BIT RCC_AHBENR_CRCEN
#else
#error "crc32_stm32.c: unknown CRC clock enable bit for this part"
#endif

#define LC_CRC_POLY 0x04C11DB7u
/* POLYSIZE 00 (32 bit), output reversed; input reversed by byte or by word. */
#define LC_CRC_CR_BYTES (CRC_CR_REV_IN_0 | CRC_CR_REV_OUT)
#define LC_CRC_CR_WORDS (CRC_CR_REV_IN | CRC_CR_REV_OUT)

enum { CRC_UNIT_UNTESTED = 0, CRC_UNIT_ACTIVE = 1, CRC_UNIT_FAILED = 2 };
static uint8_t crc_unit_state = CRC_UNIT_UNTESTED;

__attribute__((weak)) uint32_t launchcore_crc32_lock(void)
{
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    return primask;
}

__attribute__((weak)) void launchcore_crc32_unlock(uint32_t token)
{
    __set_PRIMASK(token);
}

typedef struct {
    uint32_t token;
    uint32_t cr;
    uint32_t pol;
    uint32_t init;
    uint32_t data; /* the CRC register, read without output reversal */
    bool clock_was_on;
} crc_window_t;

static void window_open(crc_window_t *w)
{
    w->token = launchcore_crc32_lock();
    w->clock_was_on = (LC_CRC_CLOCK_REG & LC_CRC_CLOCK_BIT) != 0u;
    if (!w->clock_was_on) {
        LC_CRC_CLOCK_REG |= LC_CRC_CLOCK_BIT;
        (void)LC_CRC_CLOCK_REG; /* the clock is running once this read returns */
    }
    w->cr = LC_CRC_CR_READ() & ~(uint32_t)CRC_CR_RESET;
    w->pol = LC_CRC_POL_READ();
    w->init = LC_CRC_INIT_READ();
    LC_CRC_CR_WRITE(w->cr & ~(uint32_t)CRC_CR_REV_OUT); /* no RESET: only the read format changes */
    w->data = LC_CRC_DR_READ();
}

static void window_close(const crc_window_t *w)
{
    LC_CRC_POL_WRITE(w->pol);
    LC_CRC_INIT_WRITE(w->data);
    LC_CRC_CR_WRITE(w->cr | CRC_CR_RESET); /* loads the saved register, restores CR */
    LC_CRC_INIT_WRITE(w->init);
    if (!w->clock_was_on) LC_CRC_CLOCK_REG &= ~(uint32_t)LC_CRC_CLOCK_BIT;
    launchcore_crc32_unlock(w->token);
}

/* One out-of-line copy of the software CRC-32 for the fallback and the
 * self-test. */
__attribute__((noinline)) static uint32_t software_raw(uint32_t raw, const uint8_t *p, size_t len)
{
    return launchcore_crc32_software_raw(raw, p, len);
}

/* Continues zlib's raw (pre-inversion) CRC register over len bytes on the
 * unit. Only inside a window. */
static uint32_t crc_unit_run(uint32_t raw, const uint8_t *p, size_t len)
{
    LC_CRC_POL_WRITE(LC_CRC_POLY);
    LC_CRC_INIT_WRITE(__RBIT(raw));
    LC_CRC_CR_WRITE(LC_CRC_CR_BYTES | CRC_CR_RESET);
    size_t lead = (size_t)(0u - (uintptr_t)p) & 3u;
    if (lead > len) lead = len;
    len -= lead;
    while (lead-- != 0u) LC_CRC_DR_WRITE8(*p++);
    if (len >= 4u) {
        /* The unit takes 4 AHB cycles per word, so this loop keeps it busy
         * without unrolling. */
        LC_CRC_CR_WRITE(LC_CRC_CR_WORDS);
        for (; len >= 4u; len -= 4u, p += 4u) {
            uint32_t word;
            memcpy(&word, p, 4u);
            LC_CRC_DR_WRITE32(word);
        }
        LC_CRC_CR_WRITE(LC_CRC_CR_BYTES);
    }
    while (len-- != 0u) LC_CRC_DR_WRITE8(*p++);
    return LC_CRC_DR_READ();
}

/* Known answers against the software CRC-32. Only inside a window. */
static bool crc_unit_matches_software(void)
{
    static const uint8_t check[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    static const _Alignas(4) uint8_t pattern[24] = {
        0x00u, 0xFFu, 0x80u, 0x01u, 0x7Fu, 0xFEu, 0x5Au, 0xA5u, 0x12u, 0x34u, 0x56u, 0x78u,
        0x9Au, 0xBCu, 0xDEu, 0xF0u, 0xC3u, 0x3Cu, 0x69u, 0x96u, 0x0Fu, 0xF0u, 0xAAu, 0x55u};
    static const uint8_t lengths[] = {0u, 1u, 3u, 4u, 7u, 8u, 13u, 20u};
    if (~crc_unit_run(0xFFFFFFFFu, check, sizeof(check)) != LAUNCHCORE_CRC32_CHECK_VALUE) return false;
    uint32_t split = crc_unit_run(crc_unit_run(0xFFFFFFFFu, check, 4u), check + 4u, 5u);
    if (~split != LAUNCHCORE_CRC32_CHECK_VALUE) return false;
    uint32_t seed = 0x2545F491u;
    for (size_t offset = 0u; offset < 4u; ++offset) {
        for (size_t i = 0u; i < sizeof(lengths); ++i) {
            seed = seed * 1664525u + 1013904223u;
            const uint8_t *p = &pattern[offset];
            if (crc_unit_run(seed, p, lengths[i]) != software_raw(seed, p, lengths[i])) {
                return false;
            }
        }
    }
    return true;
}

bool launchcore_crc32_self_test(void)
{
    crc_window_t w;
    window_open(&w);
    bool ok = crc_unit_matches_software();
    crc_unit_state = ok ? CRC_UNIT_ACTIVE : CRC_UNIT_FAILED;
    window_close(&w);
    return ok;
}

bool launchcore_crc32_hardware_active(void)
{
    if (crc_unit_state == CRC_UNIT_UNTESTED) (void)launchcore_crc32_self_test();
    return crc_unit_state == CRC_UNIT_ACTIVE;
}

uint32_t launchcore_crc32_update(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t raw = ~crc;
    while (len != 0u) {
        if (crc_unit_state == CRC_UNIT_FAILED) {
            raw = software_raw(raw, p, len);
            break;
        }
        size_t take = len < LAUNCHCORE_CRC32_STM32_CHUNK ? len : LAUNCHCORE_CRC32_STM32_CHUNK;
        crc_window_t w;
        window_open(&w);
        if (crc_unit_state == CRC_UNIT_UNTESTED) {
            crc_unit_state = crc_unit_matches_software() ? CRC_UNIT_ACTIVE : CRC_UNIT_FAILED;
        }
        bool hardware = crc_unit_state == CRC_UNIT_ACTIVE;
        if (hardware) raw = crc_unit_run(raw, p, take);
        window_close(&w);
        if (!hardware) continue; /* software takes the rest */
        p += take;
        len -= take;
    }
    return ~raw;
}

uint32_t launchcore_crc32(const void *data, size_t len)
{
    return launchcore_crc32_update(0u, data, len);
}
