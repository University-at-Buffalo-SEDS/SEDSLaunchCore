#include "fake_stm32_hal.h"

#include "launchcore/image.h"

#include <string.h>

void fake_sw_sha256_init(launchcore_sha256_ctx_t *ctx);
void fake_sw_sha256_update(launchcore_sha256_ctx_t *ctx, const void *data, size_t len);
void fake_sw_sha256_final(launchcore_sha256_ctx_t *ctx, uint8_t out[32]);

HASH_TypeDef fake_hash_regs;
bool fake_hash_clock_enabled;
fake_hash_state_t fake_hash;

static launchcore_sha256_ctx_t engine;
static bool engine_ready;

void fake_hash_reset(void)
{
    memset(&fake_hash, 0, sizeof(fake_hash));
    fake_hash_clock_enabled = false;
    engine_ready = false;
}

HAL_StatusTypeDef HAL_HASH_Init(HASH_HandleTypeDef *hhash)
{
    fake_hash.init_calls++;
    engine_ready = false;
    if (hhash == NULL || !fake_hash_clock_enabled || fake_hash.fail_init) return HAL_ERROR;
#if FAKE_HAL_NEW_API
    if (hhash->Instance != HASH || hhash->Init.DataType != HASH_BYTE_SWAP ||
        hhash->Init.Algorithm != HASH_ALGOSELECTION_SHA256) {
        return HAL_ERROR;
    }
#else
    if (hhash->Init.DataType != HASH_DATATYPE_8B) return HAL_ERROR;
#endif
    hhash->State = 1u;
    fake_sw_sha256_init(&engine);
    engine_ready = true;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_HASH_DeInit(HASH_HandleTypeDef *hhash)
{
    fake_hash.deinit_calls++;
    engine_ready = false;
    if (hhash != NULL) hhash->State = 0u;
    return HAL_OK;
}

static HAL_StatusTypeDef accumulate(const uint8_t *in, uint32_t size)
{
    fake_hash.accumulate_calls++;
    if (!engine_ready) {
        fake_hash.calls_while_idle++;
        return HAL_ERROR;
    }
    if ((size % 4u) != 0u) {
        fake_hash.bad_size_calls++;
        return HAL_ERROR;
    }
    if ((size % 64u) != 0u) fake_hash.partial_block_calls++;
    if (((uintptr_t)in & 3u) != 0u) fake_hash.unaligned_calls++;
    if (fake_hash.fail_accumulate_call == fake_hash.accumulate_calls) return HAL_TIMEOUT;
    fake_hash.accumulated_bytes += size;
    fake_sw_sha256_update(&engine, in, size);
    return HAL_OK;
}

static HAL_StatusTypeDef accumulate_last(const uint8_t *in, uint32_t size, uint8_t *out, uint32_t timeout)
{
    fake_hash.last_calls++;
    fake_hash.last_timeout = timeout;
    if (!engine_ready) {
        fake_hash.calls_while_idle++;
        return HAL_ERROR;
    }
    if (fake_hash.fail_last) {
        memset(out, 0xEE, 32u); /* garbage the backend must not leak */
        return HAL_ERROR;
    }
    fake_sw_sha256_update(&engine, in, size);
    fake_sw_sha256_final(&engine, out);
    engine_ready = false;
    return HAL_OK;
}

#if FAKE_HAL_NEW_API
HAL_StatusTypeDef HAL_HASH_Accumulate(HASH_HandleTypeDef *hhash, const uint8_t *const pInBuffer, uint32_t Size,
                                      uint32_t Timeout)
{
    (void)hhash;
    (void)Timeout;
    return accumulate(pInBuffer, Size);
}

HAL_StatusTypeDef HAL_HASH_AccumulateLast(HASH_HandleTypeDef *hhash, const uint8_t *const pInBuffer, uint32_t Size,
                                          uint8_t *const pOutBuffer, uint32_t Timeout)
{
    (void)hhash;
    return accumulate_last(pInBuffer, Size, pOutBuffer, Timeout);
}
#else
HAL_StatusTypeDef HAL_HASHEx_SHA256_Accmlt(HASH_HandleTypeDef *hhash, const uint8_t *const pInBuffer, uint32_t Size)
{
    (void)hhash;
    return accumulate(pInBuffer, Size);
}

HAL_StatusTypeDef HAL_HASHEx_SHA256_Accmlt_End(HASH_HandleTypeDef *hhash, const uint8_t *const pInBuffer,
                                               uint32_t Size, uint8_t *const pOutBuffer, uint32_t Timeout)
{
    (void)hhash;
    return accumulate_last(pInBuffer, Size, pOutBuffer, Timeout);
}
#endif
