/*
 * First stage: starts one of two bootloader copies (launchcore/first_stage.h,
 * docs/two_bootloader_copies.md). One source for every chip family; what
 * differs is in first_stage_chips.h.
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
 * With no good copy it starts the chip's own ROM loader.
 * The build passes the addresses (launchcore_add_first_stage()).
 */
#include "launchcore/first_stage.h"
#include "first_stage_chips.h"

#include <stdbool.h>

#define COPY_SIZE FIRST_STAGE_COPY_SIZE
#define RAM FIRST_STAGE_RAM_BASE
#define HANDOFF FIRST_STAGE_HANDOFF

#if FS_TORN_NMI
/* The NMI handler's note that a double ECC error happened: the top word of the
 * first stage's own stack, which starts below it. Not a variable: there is no
 * start-up code. */
#define TORN_NOTE (FIRST_STAGE_STACK - 4u)
#define STACK_TOP (FIRST_STAGE_STACK - 8u)
#else
#define STACK_TOP FIRST_STAGE_STACK
#endif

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

#if FS_TORN_NMI
/* NMI: a double ECC error in flash. With no clocks or peripherals set up it is
 * the only NMI source, as long as the SRAM ECC/parity option bits are off or
 * the hand-off and this stack are outside that SRAM (G4 SRAM_PE, U5 SRAM2_ECC,
 * H5 SRAM ECC). Clear it, so that it does not come back, and note it. */
void first_stage_nmi(void)
{
    put(FS_ECCR, FS_ECC_FLAGS);
#ifdef FS_ECCC_AT
    put(FS_ECCC_AT, FS_ECCC_FLAG);
#endif
    put(TORN_NOTE, 1u);
    barrier();
}

/* Clears the ECC flags, so that a left-over one cannot hide the next double
 * error, and the note. */
static void torn_forget(void)
{
    put(FS_ECCR, FS_ECC_FLAGS);
#ifdef FS_ECCC_AT
    put(FS_ECCC_AT, FS_ECCC_FLAG);
#endif
    put(TORN_NOTE, 0u);
    barrier();
}

/* The note, or ECCD itself if the NMI has not been taken yet. */
static bool torn_seen(void)
{
    barrier();
    /* ECCD first: an NMI taken between the two reads clears ECCD and sets the
     * note, so reading the note second still sees it. */
    return (get(FS_ECCR) & FS_ECCD_MASK) != 0u || get(TORN_NOTE) != 0u;
}
#else
static void torn_forget(void) {}
static bool torn_seen(void) { return false; }
#endif

#ifndef FIRST_STAGE_HOST_TEST
#if FS_TORN_BUS_FAULT
/* A flash word torn by a power loss is a bus fault when it is read. Ignore
 * those: whatever is read instead fails the CRC. */
static void ignore_bus_faults(void)
{
    __asm volatile("cpsid f" ::: "memory");
    put(SCB_CCR, get(SCB_CCR) | CCR_BFHFNMIGN);
    barrier();
}
#else
static void ignore_bus_faults(void) {}
#endif

__attribute__((noreturn)) static void jump(uint32_t vectors)
{
    const uint32_t sp = get(vectors), start = get(vectors + 4u);
    /* Everything as a reset leaves it. */
    barrier();
#if FS_TORN_BUS_FAULT
    put(FS_FLASH_ERRORS_AT, FS_FLASH_ERRORS);
    put(SCB_CFSR, 0xFFFFFFFFu);
    put(SCB_CCR, get(SCB_CCR) & ~CCR_BFHFNMIGN);
#endif
#ifdef FS_LOADER_REMAP
    if (vectors == FS_SYSTEM_LOADER) {
        put(FS_LOADER_REMAP_CLOCK, get(FS_LOADER_REMAP_CLOCK) | FS_LOADER_REMAP_CLOCK_ON);
        (void)get(FS_LOADER_REMAP_CLOCK);
        put(FS_LOADER_REMAP, FS_LOADER_REMAP_SYSTEM);
    }
#endif
    put(SCB_VTOR, vectors);
    barrier();
#if FS_TORN_BUS_FAULT
    __asm volatile("msr msp, %0\n\tcpsie f\n\tisb 0xF\n\tbx %1" ::"r"(sp), "r"(start) : "memory");
#else
    __asm volatile("msr msp, %0\n\tisb 0xF\n\tbx %1" ::"r"(sp), "r"(start) : "memory");
#endif
    __builtin_unreachable();
}
#else
static void ignore_bus_faults(void) {}
#endif

/* G4: the flash data cache would answer reads of a torn word from a line
 * filled before, without an NMI. Off and emptied while the first stage runs. */
static void flash_cache_off(void)
{
#ifdef FS_FLASH_ACR
    put(FS_FLASH_ACR, get(FS_FLASH_ACR) & ~FS_FLASH_ACR_DCEN);
    put(FS_FLASH_ACR, get(FS_FLASH_ACR) | FS_FLASH_ACR_DCRST);
    put(FS_FLASH_ACR, get(FS_FLASH_ACR) & ~FS_FLASH_ACR_DCRST);
    barrier();
#endif
}

/* Before any jump: the ECC flags clear and the flash cache as a reset leaves
 * them. */
static void hand_over(void)
{
#if FS_TORN_NMI
    torn_forget();
#endif
#ifdef FS_FLASH_ACR
    put(FS_FLASH_ACR, get(FS_FLASH_ACR) | FS_FLASH_ACR_DCEN);
#endif
}

static uint32_t base_of(uint32_t copy)
{
    return copy == 0u ? FIRST_STAGE_COPY_A : FIRST_STAGE_COPY_B;
}

static bool confirmed(uint32_t copy)
{
    const uint32_t mark = base_of(copy) + LAUNCHCORE_COPY_CONFIRMED_AT(COPY_SIZE);
    torn_forget();
    for (uint32_t i = 0u; i < LAUNCHCORE_COPY_MARK_BYTES; i += 4u)
        if (get(mark + i) != LAUNCHCORE_COPY_CONFIRMED) return false;
    return !torn_seen();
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
    torn_forget();
    const uint32_t size = get(base + LAUNCHCORE_COPY_AT_SIZE);
    if (get(base) != LAUNCHCORE_COPY_HEADER_MAGIC ||
        get(base + LAUNCHCORE_COPY_AT_OFFSET) != LAUNCHCORE_COPY_IMAGE_OFFSET || size < 8u ||
        size > LAUNCHCORE_COPY_IMAGE_MAX(COPY_SIZE))
        return false;
    for (uint32_t i = 0u; i < size; i += 4u) put(RAM + i, get(base + LAUNCHCORE_COPY_IMAGE_OFFSET + i));
    barrier();
    const uint32_t start = get(RAM + 4u);
    return crc32(RAM, size) == get(base + LAUNCHCORE_COPY_AT_CRC32) && (start & 1u) != 0u && start - RAM < size &&
        !torn_seen();
}

static void start(uint32_t copy, bool trial)
{
    put(HANDOFF + 4u, copy);
    put(HANDOFF + 8u, ~copy);
    put(HANDOFF + 12u, trial ? 1u : 0u);
    put(HANDOFF, LAUNCHCORE_FIRST_STAGE_STARTED);
    if (trial) {
        /* About 32 s (LSI / 256, 4096 steps): a copy that hangs is left. */
        put(FS_IWDG_KR, 0xCCCCu);
        put(FS_IWDG_KR, 0x5555u);
        put(FS_IWDG_PR, FS_TRIAL_PR);
    }
    hand_over();
    jump(RAM);
}

void first_stage(void)
{
    ignore_bus_faults();
    flash_cache_off();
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
    /* A torn version word only changes which copy is tried first. */
    const uint32_t first = b && (!a || get(FIRST_STAGE_COPY_B + LAUNCHCORE_COPY_AT_VERSION) >
                                           get(FIRST_STAGE_COPY_A + LAUNCHCORE_COPY_AT_VERSION)) ? 1u : 0u;
    for (uint32_t i = 0u; i < 2u; ++i) {
        if (load(first ^ i)) {
            start(first ^ i, false);
            return;
        }
    }
    hand_over();
    jump(FS_SYSTEM_LOADER);
}

#ifndef FIRST_STAGE_HOST_TEST
static void fault(void)
{
    for (;;) {
    }
}

#if FS_TORN_NMI
#define NMI_VECTOR ((uint32_t)first_stage_nmi)
#else
#define NMI_VECTOR ((uint32_t)fault)
#endif

__attribute__((section(".vectors"), used)) static const uint32_t s_vectors[] = {
    STACK_TOP,       (uint32_t)first_stage, NMI_VECTOR,      (uint32_t)fault,
    (uint32_t)fault, (uint32_t)fault,       (uint32_t)fault,
};
#endif
