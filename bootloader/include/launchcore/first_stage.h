#pragma once
/*
 * Two bootloader copies behind a first stage that is never updated
 * (docs/two_bootloader_copies.md).
 *
 * FROZEN: boards in the field carry a first stage built from this layout for
 * good. Nothing here may change meaning.
 *
 * One copy is one flash sector (or more) holding a bootloader-only bundle as
 * launchcore_bundle_update_*() stages it, and two marks at its end:
 *
 *   +0            bundle header (launchcore/bundle.h); the first stage reads
 *                 magic, image offset, image size, version and CRC-32
 *   +256          bootloader image, linked to run from RAM
 *   +size - 64    TRIED mark: the copy has had its trial start
 *   +size - 32    CONFIRMED mark: an application ran well on this bootloader
 *
 * A mark is one 32-byte flash word of eight equal words. Anything else,
 * including a word torn by a power loss, means not set.
 */
#include <stdint.h>

#define LAUNCHCORE_COPY_HEADER_MAGIC 0x4C43424Eu
#define LAUNCHCORE_COPY_AT_OFFSET 12u
#define LAUNCHCORE_COPY_AT_SIZE 16u
#define LAUNCHCORE_COPY_AT_VERSION 20u
#define LAUNCHCORE_COPY_AT_CRC32 24u
#define LAUNCHCORE_COPY_IMAGE_OFFSET 256u
#define LAUNCHCORE_COPY_MARK_BYTES 32u
#define LAUNCHCORE_COPY_TRIED 0x44495254u     /* "TRID" */
#define LAUNCHCORE_COPY_CONFIRMED 0x444E4F43u /* "COND" */
#define LAUNCHCORE_COPY_TRIED_AT(copy_size) ((copy_size) - 64u)
#define LAUNCHCORE_COPY_CONFIRMED_AT(copy_size) ((copy_size) - 32u)
/* The most an image may have. */
#define LAUNCHCORE_COPY_IMAGE_MAX(copy_size) ((copy_size) - LAUNCHCORE_COPY_IMAGE_OFFSET - 64u)

/*
 * Four words of RAM that survive a reset, in both directions:
 *   bootloader -> first stage  REQUEST: start this copy once, as a trial
 *   first stage -> bootloader  STARTED: this copy is running
 * The first stage clears a request before it acts on it, so any reset during
 * the trial goes back to the confirmed copy.
 */
typedef struct {
    uint32_t magic;
    uint32_t copy; /* 0 or 1 */
    uint32_t copy_inverted;
    uint32_t trial; /* STARTED only: 1 = on trial, the watchdog runs */
} launchcore_first_stage_handoff_t;

#define LAUNCHCORE_FIRST_STAGE_REQUEST 0x3F595254u /* "TRY?" */
#define LAUNCHCORE_FIRST_STAGE_STARTED 0x314E5552u /* "RUN1" */
