/*
 * launchcore_sha256_* on the STM32 HASH peripheral through the ST HAL.
 *
 * Opt-in replacement for sha256.c: link exactly one of the two. Build with
 * the board's HAL include directories plus the HAL HASH sources
 * (stm32xxxx_hal_hash.c, and stm32xxxx_hal_hash_ex.c on families that have
 * it). The HAL header is found by family, or named explicitly with
 * LAUNCHCORE_STM32_HAL_HEADER (and LAUNCHCORE_STM32_HAL_HASH_HEADER when the
 * board's stm32xxxx_hal_conf.h does not enable HAL_HASH_MODULE_ENABLED).
 *
 * Two HAL HASH APIs exist:
 *   1  legacy (STM32U5, STM32H7): HAL_HASHEx_SHA256_Accmlt/_Accmlt_End,
 *      Init.DataType = HASH_DATATYPE_8B.
 *   2  current (STM32H5): HAL_HASH_Accumulate/AccumulateLast with
 *      Instance = HASH, Init.DataType = HASH_BYTE_SWAP,
 *      Init.Algorithm = HASH_ALGOSELECTION_SHA256.
 * HASH_BYTE_SWAP exists only in the current API and HASH_DATATYPE_8B only in
 * the legacy one, so the API is picked from those; HASH_ALGOSELECTION_SHA256
 * is defined by both and cannot tell them apart. Override with
 * LAUNCHCORE_SHA256_STM32_HAL_API=1 or 2.
 *
 * Failure behaviour: any HAL error, or invalid arguments, makes final write
 * an all-zero digest, which never matches a real SHA-256 image hash.
 *
 * Thread safety: one peripheral and one static HAL handle, so one digest at a
 * time. launchcore_sha256_lock() is taken at the start of init and
 * launchcore_sha256_unlock() released at the end of final, on every path
 * (see launchcore/sha256_stm32_hal.h). Callers must always pair init with
 * final and must not nest digests. The peripheral context is not saved or
 * restored: each init..final owns the whole peripheral.
 */
#include "launchcore/config.h"
#include "launchcore/image.h"
#include "launchcore/sha256_stm32_hal.h"

#include <stdbool.h>
#include <string.h>

#if defined(LAUNCHCORE_STM32_HAL_HEADER)
#include LAUNCHCORE_STM32_HAL_HEADER
#if defined(LAUNCHCORE_STM32_HAL_HASH_HEADER)
#include LAUNCHCORE_STM32_HAL_HASH_HEADER
#endif
#elif defined(__has_include)
#if __has_include("stm32h5xx_hal.h")
#include "stm32h5xx_hal.h"
#include "stm32h5xx_hal_hash.h"
#elif __has_include("stm32u5xx_hal.h")
#include "stm32u5xx_hal.h"
#include "stm32u5xx_hal_hash.h"
#elif __has_include("stm32h7xx_hal.h")
#include "stm32h7xx_hal.h"
#include "stm32h7xx_hal_hash.h"
#elif __has_include("stm32h7rsxx_hal.h")
#include "stm32h7rsxx_hal.h"
#include "stm32h7rsxx_hal_hash.h"
#else
#error "sha256_stm32_hal.c: no STM32 HAL with a HASH peripheral on the include path; define LAUNCHCORE_STM32_HAL_HEADER"
#endif
#else
#error "sha256_stm32_hal.c: define LAUNCHCORE_STM32_HAL_HEADER (compiler lacks __has_include)"
#endif

#ifndef LAUNCHCORE_SHA256_STM32_HAL_API
#if defined(HASH_BYTE_SWAP)
#define LAUNCHCORE_SHA256_STM32_HAL_API 2
#elif defined(HASH_DATATYPE_8B)
#define LAUNCHCORE_SHA256_STM32_HAL_API 1
#else
#error "sha256_stm32_hal.c: cannot tell the HAL HASH API apart; define LAUNCHCORE_SHA256_STM32_HAL_API=1 (Accmlt) or 2 (Accumulate)"
#endif
#endif

#if LAUNCHCORE_SHA256_STM32_HAL_API != 1 && LAUNCHCORE_SHA256_STM32_HAL_API != 2
#error "LAUNCHCORE_SHA256_STM32_HAL_API must be 1 or 2"
#endif

static HASH_HandleTypeDef launchcore_hhash;
static bool hash_failed = true; /* no digest in progress */

#if LAUNCHCORE_SHA256_BOARD_LOCK_COMPAT
__attribute__((weak)) void board_sha256_lock(void) {}
__attribute__((weak)) void board_sha256_unlock(void) {}
__attribute__((weak)) void launchcore_sha256_lock(void) { board_sha256_lock(); }
__attribute__((weak)) void launchcore_sha256_unlock(void) { board_sha256_unlock(); }
#else
__attribute__((weak)) void launchcore_sha256_lock(void) {}
__attribute__((weak)) void launchcore_sha256_unlock(void) {}
#endif

static HAL_StatusTypeDef accumulate_blocks(const uint8_t *block, uint32_t size)
{
#if LAUNCHCORE_SHA256_STM32_HAL_API == 2
    return HAL_HASH_Accumulate(&launchcore_hhash, block, size, LAUNCHCORE_SHA256_STM32_HAL_TIMEOUT_MS);
#else
    return HAL_HASHEx_SHA256_Accmlt(&launchcore_hhash, block, size);
#endif
}

static HAL_StatusTypeDef accumulate_last(const uint8_t *data, uint32_t size, uint8_t out[32])
{
#if LAUNCHCORE_SHA256_STM32_HAL_API == 2
    return HAL_HASH_AccumulateLast(&launchcore_hhash, data, size, out, LAUNCHCORE_SHA256_STM32_HAL_TIMEOUT_MS);
#else
    return HAL_HASHEx_SHA256_Accmlt_End(&launchcore_hhash, data, size, out, LAUNCHCORE_SHA256_STM32_HAL_TIMEOUT_MS);
#endif
}

/* Only whole 64-byte blocks go to the peripheral before final, so every
 * accumulate call is a multiple of 4 bytes as the HAL requires. Runs of whole
 * blocks from a word-aligned caller buffer go to the HAL in one call (the HAL
 * reads its input a word at a time); the rest is copied through ctx->block. */
#define LAUNCHCORE_SHA256_HAL_MAX_RUN 0x40000000u
static void feed_blocks(launchcore_sha256_ctx_t *ctx, const uint8_t *data, size_t len)
{
    while (len != 0u) {
        if (ctx->used == 0u && len >= sizeof(ctx->block) && ((uintptr_t)data & 3u) == 0u) {
            size_t run = len - (len % sizeof(ctx->block));
            if (run > LAUNCHCORE_SHA256_HAL_MAX_RUN) run = LAUNCHCORE_SHA256_HAL_MAX_RUN;
            if (accumulate_blocks(data, (uint32_t)run) != HAL_OK) hash_failed = true;
            data += run;
            len -= run;
            continue;
        }
        size_t take = sizeof(ctx->block) - ctx->used;
        if (take > len) take = len;
        memcpy(&ctx->block[ctx->used], data, take);
        ctx->used += take;
        data += take;
        len -= take;
        if (ctx->used == sizeof(ctx->block)) {
            if (accumulate_blocks(ctx->block, (uint32_t)sizeof(ctx->block)) != HAL_OK) hash_failed = true;
            ctx->used = 0u;
        }
    }
}

void launchcore_sha256_init(launchcore_sha256_ctx_t *ctx)
{
    launchcore_sha256_lock();
    memset(&launchcore_hhash, 0, sizeof(launchcore_hhash));
    if (ctx == NULL) {
        hash_failed = true;
        return;
    }
    memset(ctx, 0, sizeof(*ctx));
    /* Enabled here rather than in HAL_HASH_MspInit so the backend never
     * collides with a CubeMX-generated MspInit in the application. */
    __HAL_RCC_HASH_CLK_ENABLE();
#if LAUNCHCORE_SHA256_STM32_HAL_API == 2
    launchcore_hhash.Instance = HASH;
    launchcore_hhash.Init.DataType = HASH_BYTE_SWAP;
    launchcore_hhash.Init.Algorithm = HASH_ALGOSELECTION_SHA256;
#else
    launchcore_hhash.Init.DataType = HASH_DATATYPE_8B;
#endif
    hash_failed = HAL_HASH_Init(&launchcore_hhash) != HAL_OK;
}

void launchcore_sha256_update(launchcore_sha256_ctx_t *ctx, const void *data, size_t len)
{
    if (ctx == NULL || (data == NULL && len != 0u) || hash_failed) {
        hash_failed = true;
        return;
    }
    ctx->len += len;
    feed_blocks(ctx, (const uint8_t *)data, len);
}

bool launchcore_sha256_final(launchcore_sha256_ctx_t *ctx, uint8_t out[32])
{
    bool ok = false;
    if (out != NULL) {
        ok = ctx != NULL && !hash_failed &&
            accumulate_last(ctx->block, (uint32_t)ctx->used, out) == HAL_OK;
        if (!ok) memset(out, 0, 32u);
    }
    (void)HAL_HASH_DeInit(&launchcore_hhash);
    hash_failed = true; /* an update or final without a new init fails closed */
    launchcore_sha256_unlock();
    return ok;
}

bool launchcore_sha256(const void *data, size_t len, uint8_t out[32])
{
    launchcore_sha256_ctx_t ctx;
    launchcore_sha256_init(&ctx);
    launchcore_sha256_update(&ctx, data, len);
    return launchcore_sha256_final(&ctx, out);
}
