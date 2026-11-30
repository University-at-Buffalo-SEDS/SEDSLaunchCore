#pragma once
/*
 * Bootloader self-update for parts where the staging area and the bootloader
 * share one flash bank (no read-while-write), upstreamed from H7-Prototype
 * Bootloader/platform.c (s_new_bootloader, ram_rewrite_sector0,
 * platform_flash_bootloader_image).
 *
 * Sequence:
 *   1. launchcore_selfupdate_prepare()  (runs from flash, may fail safely)
 *      range checks, copy the staged image into a RAM buffer padded with
 *      0xFF, Cortex-M vector-table sanity check, CRC-32 of the RAM copy
 *      re-checked against the staged source before anything is erased.
 *   2. launchcore_selfupdate_commit()   (RAM resident, never returns)
 *      with interrupts masked by the caller: begin (unlock, wait, clear
 *      errors), erase the bootloader sector(s), program flash word by flash
 *      word, end (clear PG, lock), invalidate caches, verify against the RAM
 *      copy, then reset. Once the erase has been issued nothing returns to
 *      flash code: a failed pass is retried up to plan->attempts times and the
 *      routine resets either way (a failed rewrite needs a debugger, as on the
 *      H7 Prototype).
 *
 * After the reset the new bootloader finds BOOTLOADER_UPDATE_PENDING with a
 * bundle version equal to its own LAUNCHCORE_BOOTLOADER_VERSION and continues
 * with the bundled application (bootloader/src/bundle.c), so no metadata has
 * to be written from RAM.
 *
 * Every function the commit path reaches carries LAUNCHCORE_RAMFUNC, and the
 * ops/plan structs it reads must be in RAM (not const in flash). The linker
 * script must place .RamFunc* in a RAM output section loaded from flash and
 * copied by the startup code (the H7 bootloader.ld puts it inside .data).
 */
#include "launchcore/drivers/region.h"

#include <stdbool.h>
#include <stdint.h>

#ifndef LAUNCHCORE_RAMFUNC_SECTION
#define LAUNCHCORE_RAMFUNC_SECTION ".RamFunc"
#endif

#ifndef LAUNCHCORE_RAMFUNC
#if (defined(__arm__) || defined(__thumb__)) && defined(__GNUC__) && !defined(__clang__)
/* no-tree-loop-distribute-patterns: never turn a copy loop into a memcpy call
 * (libc lives in the flash being erased). */
#define LAUNCHCORE_RAMFUNC                                                              \
    __attribute__((section(LAUNCHCORE_RAMFUNC_SECTION), noinline,                       \
                   optimize("no-tree-loop-distribute-patterns")))
#elif defined(__arm__) || defined(__thumb__)
#define LAUNCHCORE_RAMFUNC __attribute__((section(LAUNCHCORE_RAMFUNC_SECTION), noinline))
#else
#define LAUNCHCORE_RAMFUNC
#endif
#endif

typedef enum {
    LAUNCHCORE_SELFUPDATE_OK = 0,
    LAUNCHCORE_SELFUPDATE_ERR_SIZE,
    LAUNCHCORE_SELFUPDATE_ERR_SOURCE_RANGE,
    LAUNCHCORE_SELFUPDATE_ERR_VECTOR,
    LAUNCHCORE_SELFUPDATE_ERR_COPY,
} launchcore_selfupdate_status_t;

/* Flash operations used after the erase. All LAUNCHCORE_RAMFUNC. */
typedef struct {
    void *ctx;
    bool (*begin)(void *ctx);                 /* unlock, wait idle, clear error flags */
    bool (*erase)(void *ctx);                 /* erase the bootloader sector(s) */
    void (*program_begin)(void *ctx);         /* enter programming mode */
    bool (*program_word)(void *ctx, uint32_t offset, const uint32_t *words); /* one flash word */
    bool (*end)(void *ctx);                   /* leave programming mode, lock; no errors */
    void (*invalidate)(void *ctx);            /* caches over the target before verify */
    void (*feed_watchdog)(void *ctx);
    void (*reset)(void *ctx);                 /* system reset; must not return on hardware */
} launchcore_selfupdate_ops_t;

typedef struct {
    const volatile uint8_t *target; /* flash being rewritten (read back for verify) */
    uint32_t *image;                /* RAM copy, word aligned, `capacity` bytes */
    uint32_t capacity;              /* bootloader region size */
    uint32_t word_bytes;            /* flash word (32 on the H7) */
    uint32_t size;                  /* image bytes (set by prepare) */
    uint32_t attempts;              /* erase+program passes, >= 1 (1 = H7 behaviour) */
} launchcore_selfupdate_plan_t;

typedef struct {
    uint32_t source_addr;                 /* staged image (absolute) */
    const uint8_t *source;                /* readable pointer to it */
    uint32_t size;
    launchcore_region_t staging;          /* source must lie inside */
    launchcore_region_t bootloader;       /* reset vector must point inside */
    const launchcore_region_t *stack;     /* initial SP-1 must lie in one of these */
    uint32_t stack_count;
} launchcore_selfupdate_request_t;

launchcore_selfupdate_status_t launchcore_selfupdate_prepare(const launchcore_selfupdate_request_t *req,
                                                             launchcore_selfupdate_plan_t *plan);

/* Never returns on hardware (ops->reset). Host tests return from reset by
 * longjmp. Call with interrupts disabled and the watchdog fed. */
LAUNCHCORE_RAMFUNC void launchcore_selfupdate_commit(const launchcore_selfupdate_plan_t *plan,
                                                     const launchcore_selfupdate_ops_t *ops);
