#pragma once
/*
 * Fast functions: code that runs from tightly coupled RAM or internal flash
 * instead of the slot it was loaded from (docs/fast_functions.md).
 *
 *   #include "launchcore/fast.h"
 *
 *   LAUNCHCORE_FAST_CONST float k_gain[3] = {0.1f, 0.2f, 0.3f};
 *   LAUNCHCORE_FAST_BSS float s_state[3];
 *
 *   LAUNCHCORE_FAST void filter_step(float z) { ... }
 *
 * The linker scripts of launchcore_generate_slot_linker_scripts() place the
 * sections, launchcore_add_system_xip() copies them before main(). Without an
 * ITCM_REGION, DTCM_REGION or FLASH_CODE_REGION, and in host builds, the same
 * source builds as ordinary code and data.
 *
 * LAUNCHCORE_FAST is for speed. Code that must run while the external flash is
 * not readable belongs in .itcm_text (LAUNCHCORE_XIP_FASTCODE), which the
 * isolation check covers.
 */
#include "launchcore/storage.h"

#if defined(__arm__)
#define LAUNCHCORE_FAST_SECTION(name) __attribute__((section(name)))
#else
#define LAUNCHCORE_FAST_SECTION(name)
#endif

/* Function in instruction RAM (ITCM): no wait states, no cache misses. */
#define LAUNCHCORE_FAST LAUNCHCORE_FAST_SECTION(".fast_text") __attribute__((noinline))
/* Small helper that becomes part of each fast function that calls it. */
#define LAUNCHCORE_FAST_INLINE static inline __attribute__((always_inline))
/* Function in internal flash, for when the instruction RAM is full. Only after
 * launchcore_fast_flash_install() succeeded. */
#define LAUNCHCORE_FLASH_FAST LAUNCHCORE_FAST_SECTION(".flash_text") __attribute__((noinline))

/* Data in DTCM: constants, variables with a start value, variables that start
 * at zero. The CPU reaches it without wait states; the DMA controllers do not. */
#define LAUNCHCORE_FAST_CONST LAUNCHCORE_FAST_SECTION(".dtcm_data.const") const
#define LAUNCHCORE_FAST_DATA LAUNCHCORE_FAST_SECTION(".dtcm_data.var")
#define LAUNCHCORE_FAST_BSS LAUNCHCORE_FAST_SECTION(".dtcm_bss.var")
/* Constants next to the LAUNCHCORE_FLASH_FAST functions. */
#define LAUNCHCORE_FLASH_CONST LAUNCHCORE_FAST_SECTION(".flash_text.const") const

typedef enum {
    LAUNCHCORE_FAST_FLASH_FAILED = -1, /* do not call the functions */
    LAUNCHCORE_FAST_FLASH_NONE = 0,    /* the image has no such functions */
    LAUNCHCORE_FAST_FLASH_CURRENT,     /* already there */
    LAUNCHCORE_FAST_FLASH_INSTALLED,   /* erased and written now */
} launchcore_fast_flash_status_t;

/* Puts this image's LAUNCHCORE_FLASH_FAST functions into FLASH_CODE_REGION,
 * unless they are there already. Call once at start-up, before the first of
 * them can run, with a driver that may write the region. The region is compared
 * with the image at every start, so an update, a rollback or a power loss in
 * the middle is put right by the next start. */
launchcore_fast_flash_status_t launchcore_fast_flash_install(const launchcore_storage_driver_t *driver);

/* The same for explicit addresses; code_size is a multiple of the write unit. */
launchcore_fast_flash_status_t launchcore_fast_flash_install_at(const launchcore_storage_driver_t *driver,
                                                                uint32_t region, uint32_t region_size,
                                                                const void *code, uint32_t code_size);
