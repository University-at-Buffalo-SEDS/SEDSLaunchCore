/*
 * First stage for STM32H72x/73x: starts one of two bootloader copies
 * (launchcore/first_stage.h, docs/two_bootloader_copies.md).
 *
 * It is flashed once by SWD and never updated, so it does as little as
 * possible: no clock set-up, no interrupts, no library, and it never erases or
 * programs flash. It
 *
 *   1. takes a request for a trial start, and clears it
 *   2. picks the copy: the requested one, else the newest confirmed one
 *   3. copies it to RAM, checks its CRC-32, and tries the other copy if it is bad
 *   4. starts it (with the watchdog, if on trial)
 *
 * With no good copy it starts the chip's own USB/UART loader.
 * The build passes the addresses (launchcore_add_first_stage()).
 */
#include "launchcore/first_stage.h"

#include <stdbool.h>

#define COPY_SIZE FIRST_STAGE_COPY_SIZE
#define RAM FIRST_STAGE_RAM_BASE
#define HANDOFF FIRST_STAGE_HANDOFF

#ifdef FIRST_STAGE_HOST_TEST
uint32_t first_stage_get(uint32_t address);
void first_stage_put(uint32_t address, uint32_t value);
void first_stage_jump(uint32_t vectors);
#define get first_stage_get
#define put first_stage_put
#define jump first_stage_jump
static void barrier(void) {}
#else
static uint32_t get(uint32_t address) { return *(const volatile uint32_t *)address; }
static void put(uint32_t address, uint32_t value) { *(volatile uint32_t *)address = value; }
static void barrier(void) { __asm volatile("dsb 0xF\n\tisb 0xF" ::: "memory"); }
#endif

#define SCB_VTOR 0xE000ED08u
#define SCB_CCR 0xE000ED14u
#define SCB_CFSR 0xE000ED28u
#define CCR_BFHFNMIGN (1u << 8)
#define FLASH_CCR1 0x52002014u
#define FLASH_READ_ERRORS 0x07800000u /* RDPERR, RDSERR, SNECCERR, DBECCERR */
#define IWDG1_KR 0x58004800u
#define IWDG1_PR 0x58004804u
#define SYSTEM_LOADER 0x1FF00000u /* what BOOT0 = 1 starts (BOOT_ADD1) */

#ifndef FIRST_STAGE_HOST_TEST
/* A flash word torn by a power loss is a bus fault when it is read. Ignore
 * those: whatever is read instead fails the CRC. */
static void ignore_bus_faults(void)
{
    __asm volatile("cpsid f" ::: "memory");
    put(SCB_CCR, get(SCB_CCR) | CCR_BFHFNMIGN);
    barrier();
}

__attribute__((noreturn)) static void jump(uint32_t vectors)
{
    const uint32_t sp = get(vectors), start = get(vectors + 4u);
    /* Everything as a reset leaves it. */
    barrier();
    put(FLASH_CCR1, FLASH_READ_ERRORS);
    put(SCB_CFSR, 0xFFFFFFFFu);
    put(SCB_CCR, get(SCB_CCR) & ~CCR_BFHFNMIGN);
    put(SCB_VTOR, vectors);
    barrier();
    __asm volatile("msr msp, %0\n\tcpsie f\n\tisb 0xF\n\tbx %1" ::"r"(sp), "r"(start) : "memory");
    __builtin_unreachable();
}
#else
static void ignore_bus_faults(void) {}
#endif

static uint32_t base_of(uint32_t copy)
{
    return copy == 0u ? FIRST_STAGE_COPY_A : FIRST_STAGE_COPY_B;
}

static bool confirmed(uint32_t copy)
{
    const uint32_t mark = base_of(copy) + LAUNCHCORE_COPY_CONFIRMED_AT(COPY_SIZE);
    for (uint32_t i = 0u; i < LAUNCHCORE_COPY_MARK_BYTES; i += 4u)
        if (get(mark + i) != LAUNCHCORE_COPY_CONFIRMED) return false;
    return true;
}

/* CRC-32 (IEEE, as launchcore_crc32) of whole words plus a tail in RAM. */
static uint32_t crc32(uint32_t address, uint32_t size)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < size; ++i) {
        crc ^= (get(address + (i & ~3u)) >> (8u * (i & 3u))) & 0xFFu;
        for (uint32_t bit = 0u; bit < 8u; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

/* Copies the bootloader to RAM. True if it is whole and made to run there. */
static bool load(uint32_t copy)
{
    const uint32_t base = base_of(copy);
    const uint32_t size = get(base + LAUNCHCORE_COPY_AT_SIZE);
    if (get(base) != LAUNCHCORE_COPY_HEADER_MAGIC ||
        get(base + LAUNCHCORE_COPY_AT_OFFSET) != LAUNCHCORE_COPY_IMAGE_OFFSET || size < 8u ||
        size > LAUNCHCORE_COPY_IMAGE_MAX(COPY_SIZE))
        return false;
    for (uint32_t i = 0u; i < size; i += 4u) put(RAM + i, get(base + LAUNCHCORE_COPY_IMAGE_OFFSET + i));
    barrier();
    const uint32_t start = get(RAM + 4u);
    return crc32(RAM, size) == get(base + LAUNCHCORE_COPY_AT_CRC32) && (start & 1u) != 0u && start - RAM < size;
}

static void start(uint32_t copy, bool trial)
{
    put(HANDOFF + 4u, copy);
    put(HANDOFF + 8u, ~copy);
    put(HANDOFF + 12u, trial ? 1u : 0u);
    put(HANDOFF, LAUNCHCORE_FIRST_STAGE_STARTED);
    if (trial) {
        /* About 32 s (LSI / 256, 4096 steps): a copy that hangs is left. */
        put(IWDG1_KR, 0xCCCCu);
        put(IWDG1_KR, 0x5555u);
        put(IWDG1_PR, 6u);
    }
    jump(RAM);
}

void first_stage(void)
{
    ignore_bus_faults();
    const uint32_t wanted = get(HANDOFF + 4u);
    const bool trial = get(HANDOFF) == LAUNCHCORE_FIRST_STAGE_REQUEST && wanted < 2u &&
                       get(HANDOFF + 8u) == ~wanted;
    put(HANDOFF, 0u);
    barrier();
    if (trial && load(wanted)) {
        start(wanted, true);
        return;
    }
    const bool a = confirmed(0u), b = confirmed(1u);
    const uint32_t first = b && (!a || get(FIRST_STAGE_COPY_B + LAUNCHCORE_COPY_AT_VERSION) >
                                           get(FIRST_STAGE_COPY_A + LAUNCHCORE_COPY_AT_VERSION)) ? 1u : 0u;
    for (uint32_t i = 0u; i < 2u; ++i) {
        if (load(first ^ i)) {
            start(first ^ i, false);
            return;
        }
    }
    jump(SYSTEM_LOADER);
}

#ifndef FIRST_STAGE_HOST_TEST
static void fault(void)
{
    for (;;) {
    }
}

__attribute__((section(".vectors"), used)) static const uint32_t s_vectors[] = {
    FIRST_STAGE_STACK, (uint32_t)first_stage, (uint32_t)fault, (uint32_t)fault,
    (uint32_t)fault,   (uint32_t)fault,       (uint32_t)fault,
};
#endif
