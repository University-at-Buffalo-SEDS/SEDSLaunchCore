#pragma once
/*
 * Optional application-side backend for execute-in-place (XIP) applications
 * that program the external flash they are running from.
 *
 * A NOR device without read-while-write banks (for example the S26HL512T
 * HyperFlash) stops serving instruction fetches for the whole device as soon
 * as the controller leaves memory-mapped mode to issue a command. Interrupt
 * vectors and handlers live in that flash too. So every command sequence runs
 * from RAM that the CPU can fetch from (ITCM on Cortex-M7) with interrupts
 * masked, and the critical sections are kept short:
 *
 *   - page program: one critical section per page (at most one write buffer,
 *     ~1 ms for a 512 B HyperFlash page);
 *   - sector erase (~0.8 s): started, then polled for at most one slice
 *     budget (2 ms by default); if still running it is suspended, the device
 *     returns to memory-mapped mode, interrupts are re-enabled and the caller
 *     yields (launchcore_xip_yield()), then the erase is resumed for the next
 *     slice.
 *
 * Offsets passed to launchcore_xip_flash_*() are relative to the flash base;
 * launchcore_xip_flash_storage_driver takes absolute (memory-mapped)
 * addresses like every LaunchCore storage driver, so the update library can
 * write the inactive slot through it.
 *
 * Nothing reachable from a LAUNCHCORE_XIP_FASTCODE function may live in the
 * flash being programmed. Compile xip_flash_writer.c and the device binding
 * with -fno-builtin -fno-tree-loop-distribute-patterns and check the linked
 * ELF with tools/check_section_isolation.py (see docs/xip_applications.md).
 *
 * The ITCM side calls the device and platform through the extern hooks below
 * (never through function pointers: an indirect branch cannot be checked for
 * isolation). xip_flash_writer_cortexm.c provides the platform hooks for
 * ARMv7-M/ARMv8-M; xip_flash_hyperbus.c binds the device hooks to a HyperBus
 * driver with the hb_flash_* interface.
 */
#include <stdbool.h>
#include <stdint.h>

#include "launchcore/config.h"
#include "launchcore/storage.h"

/* Every macro below may be overridden with a compiler definition or from
 * LAUNCHCORE_CONFIG_FILE (see launchcore/config.h). */

/* Section that holds the code which runs while the flash is not mapped. The
 * application linker script must place it in fetchable RAM and copy it there
 * before first use (system_xip.c does). */
#ifndef LAUNCHCORE_XIP_FASTCODE_SECTION
#define LAUNCHCORE_XIP_FASTCODE_SECTION ".itcm_text"
#endif

#ifndef LAUNCHCORE_XIP_FASTCODE
#if defined(__arm__) || defined(__thumb__)
#define LAUNCHCORE_XIP_FASTCODE __attribute__((section(LAUNCHCORE_XIP_FASTCODE_SECTION), noinline))
#else
/* Host builds (unit tests): keep the call structure, no section placement. */
#define LAUNCHCORE_XIP_FASTCODE __attribute__((noinline))
#endif
#endif

/* Defaults (hardware-tested on the S26HL512T at 550 MHz). Each can also be
 * set per instance in launchcore_xip_writer_config_t. */
#ifndef LAUNCHCORE_XIP_ERASE_SLICE_US
#define LAUNCHCORE_XIP_ERASE_SLICE_US 2000u
#endif
#ifndef LAUNCHCORE_XIP_ERASE_TIMEOUT_MS
#define LAUNCHCORE_XIP_ERASE_TIMEOUT_MS 12000u
#endif
/* Largest page the program path buffers on the stack. */
#ifndef LAUNCHCORE_XIP_MAX_PAGE_BYTES
#define LAUNCHCORE_XIP_MAX_PAGE_BYTES 512u
#endif
/* Pointer through which the mapped flash is read (overridden by host tests). */
#ifndef LAUNCHCORE_XIP_MMAP_PTR
#define LAUNCHCORE_XIP_MMAP_PTR(addr) ((const void *)(uintptr_t)(addr))
#endif

/* Device status, numerically identical to H7-Prototype's hb_status_t so a
 * HyperBus binding can return its status unchanged. */
typedef enum {
    LAUNCHCORE_XIP_OK = 0,
    LAUNCHCORE_XIP_ERR_TIMEOUT,
    LAUNCHCORE_XIP_ERR_PROGRAM,
    LAUNCHCORE_XIP_ERR_ERASE,
    LAUNCHCORE_XIP_ERR_LOCKED,
    LAUNCHCORE_XIP_ERR_ARG,
    LAUNCHCORE_XIP_ERR_PROBE,
    LAUNCHCORE_XIP_ERR_VERIFY,
    LAUNCHCORE_XIP_BUSY, /* erase slice ended with the erase suspended */
} launchcore_xip_status_t;

/* Status register bits returned by launchcore_xip_dev_read_status() and
 * launchcore_xip_dev_wait_ready() (HyperFlash / Infineon NOR status layout). */
#define LAUNCHCORE_XIP_SR_DRB (1u << 7)   /* device ready */
#define LAUNCHCORE_XIP_SR_ESSB (1u << 6)  /* erase suspended */
#define LAUNCHCORE_XIP_SR_ESB (1u << 5)   /* erase error */
#define LAUNCHCORE_XIP_SR_PSB (1u << 4)   /* program error */
#define LAUNCHCORE_XIP_SR_WBASB (1u << 3) /* write buffer abort */
#define LAUNCHCORE_XIP_SR_PSSB (1u << 2)  /* program suspended */
#define LAUNCHCORE_XIP_SR_SLSB (1u << 1)  /* sector locked */

typedef struct {
    uint32_t flash_base;       /* memory-mapped base of the device, e.g. 0x90000000 */
    uint32_t flash_size;       /* bytes */
    uint32_t sector_bytes;     /* erase unit */
    uint32_t page_bytes;       /* program unit bound, <= LAUNCHCORE_XIP_MAX_PAGE_BYTES */
    uint32_t ecc_unit_bytes;   /* writes are padded with 0xFF to this unit (power of two) */
    uint32_t erase_slice_us;   /* 0 = LAUNCHCORE_XIP_ERASE_SLICE_US */
    uint32_t erase_timeout_ms; /* 0 = LAUNCHCORE_XIP_ERASE_TIMEOUT_MS */
    /* Optional: when set, the storage driver only erases/writes slot A/B and
     * reports this layout; otherwise the whole device window is writable. */
    const launchcore_storage_layout_t *layout;
} launchcore_xip_writer_config_t;

typedef struct {
    uint32_t sectors_erased;
    uint32_t erase_slices_max;
    uint32_t erase_timeouts;
    uint32_t pages_programmed;
    uint32_t program_errors;
} launchcore_xip_writer_stats_t;

/* Arm the writer (the configuration is copied). Call once the device is known
 * to be usable, e.g. after checking the bootloader's hand-off that it probed
 * the flash. Until then every operation fails. Returns false (and stays
 * disarmed) for an invalid configuration. */
bool launchcore_xip_writer_init(const launchcore_xip_writer_config_t *config);
void launchcore_xip_writer_deinit(void);
const launchcore_xip_writer_stats_t *launchcore_xip_writer_stats(void);

/* Offset-based backend (offsets relative to flash_base). All return 0 on success. */
bool launchcore_xip_flash_available(void);
/* Erase the sector containing offset in suspend/resume slices. */
int launchcore_xip_flash_erase_sector(uint32_t offset);
/* Program within one page. offset is ecc-unit aligned; a length that is not a
 * multiple of the unit is padded with 0xFF. data may live anywhere: it is
 * copied to a stack buffer before the flash leaves memory-mapped mode. */
int launchcore_xip_flash_program(uint32_t offset, const void *data, uint32_t len);
int launchcore_xip_flash_read(uint32_t offset, void *data, uint32_t len);
int launchcore_xip_flash_enable_mmap(void);

/* Absolute-address storage driver over the backend: erase erases every
 * sector of a sector-aligned range, write splits at page boundaries and
 * verifies through the memory map, with D-cache invalidation after both.
 * Route the external slot range of a board driver to it, or register it
 * directly when all update storage is the XIP flash. */
extern const launchcore_storage_driver_t launchcore_xip_flash_storage_driver;

/* ---------------------------------------------------------------- hooks
 *
 * Called with the flash out of memory-mapped mode and interrupts masked:
 * every one must be LAUNCHCORE_XIP_FASTCODE (or otherwise run from RAM) and
 * call nothing in the flash. Signatures mirror H7-Prototype's hb_flash_*. */
LAUNCHCORE_XIP_FASTCODE uint32_t launchcore_xip_crit_enter(void);
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_crit_exit(uint32_t state);
LAUNCHCORE_XIP_FASTCODE uint32_t launchcore_xip_cycles(void);
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_enter_mmap(void);
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_exit_mmap(void);
LAUNCHCORE_XIP_FASTCODE uint16_t launchcore_xip_dev_read_status(void);
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_clear_status(void);
/* timeout_cycles == 0 waits for as long as the device stays busy. */
LAUNCHCORE_XIP_FASTCODE launchcore_xip_status_t launchcore_xip_dev_wait_ready(uint32_t timeout_cycles,
                                                                              uint16_t *status_out);
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_erase_start(uint32_t offset);
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_erase_suspend(void);
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_erase_resume(void);
/* data is in RAM; the range does not cross a page. */
LAUNCHCORE_XIP_FASTCODE launchcore_xip_status_t launchcore_xip_dev_program_page(uint32_t offset,
                                                                                const uint8_t *data,
                                                                                uint32_t len);

/* Called from ordinary (flash-resident) code, interrupts enabled. */
void launchcore_xip_cycle_counter_init(void);
uint32_t launchcore_xip_cpu_hz(void);
uint32_t launchcore_xip_millis(void);
void launchcore_xip_dcache_invalidate(uint32_t addr, uint32_t len);
/* Between erase slices. Weak default (xip_flash_writer_cortexm.c): return
 * immediately (bare metal). An RTOS application sleeps one tick when called
 * from a thread, e.g. ThreadX:
 *   if (tx_thread_identify() != TX_NULL) tx_thread_sleep(1); */
void launchcore_xip_yield(void);
