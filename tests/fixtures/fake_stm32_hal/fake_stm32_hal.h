#pragma once
/*
 * Minimal host stand-in for the STM32 HAL HASH driver, used to compile and
 * test bootloader/src/sha256_stm32_hal.c. The digest is computed with
 * LaunchCore's software SHA-256 (renamed, see fake_sw_sha256.c).
 *
 * FAKE_HAL_NEW_API=1 models the STM32H5 API (HAL_HASH_Accumulate, Instance,
 * HASH_BYTE_SWAP); otherwise the STM32U5/H7 legacy API (HAL_HASHEx_SHA256_*).
 * Only the names the backend uses are provided, with the HAL's signatures.
 */
#include <stdbool.h>
#include <stdint.h>

typedef enum { HAL_OK = 0, HAL_ERROR = 1, HAL_BUSY = 2, HAL_TIMEOUT = 3 } HAL_StatusTypeDef;

typedef struct {
    uint32_t CR;
} HASH_TypeDef;

extern HASH_TypeDef fake_hash_regs;
extern bool fake_hash_clock_enabled;
#define __HAL_RCC_HASH_CLK_ENABLE() do { fake_hash_clock_enabled = true; } while (0)

#if FAKE_HAL_NEW_API
#define HASH ((HASH_TypeDef *)&fake_hash_regs)
#define HASH_ALGOSELECTION_SHA256 0x00040080u
#define HASH_BYTE_SWAP 0x00000020u
typedef struct {
    uint32_t DataType;
    uint32_t KeySize;
    uint8_t *pKey;
    uint32_t Algorithm;
} HASH_ConfigTypeDef;
typedef struct {
    HASH_TypeDef *Instance;
    HASH_ConfigTypeDef Init;
    uint32_t State;
} HASH_HandleTypeDef;
HAL_StatusTypeDef HAL_HASH_Accumulate(HASH_HandleTypeDef *hhash, const uint8_t *const pInBuffer, uint32_t Size,
                                      uint32_t Timeout);
HAL_StatusTypeDef HAL_HASH_AccumulateLast(HASH_HandleTypeDef *hhash, const uint8_t *const pInBuffer, uint32_t Size,
                                          uint8_t *const pOutBuffer, uint32_t Timeout);
#else
/* The legacy API also defines HASH_ALGOSELECTION_SHA256; only the data-type
 * names differ. */
#define HASH_ALGOSELECTION_SHA256 0x00040080u
#define HASH_DATATYPE_8B 0x00000020u
typedef struct {
    uint32_t DataType;
    uint32_t KeySize;
    uint8_t *pKey;
} HASH_InitTypeDef;
typedef struct {
    HASH_InitTypeDef Init;
    uint32_t State;
} HASH_HandleTypeDef;
HAL_StatusTypeDef HAL_HASHEx_SHA256_Accmlt(HASH_HandleTypeDef *hhash, const uint8_t *const pInBuffer, uint32_t Size);
HAL_StatusTypeDef HAL_HASHEx_SHA256_Accmlt_End(HASH_HandleTypeDef *hhash, const uint8_t *const pInBuffer,
                                               uint32_t Size, uint8_t *const pOutBuffer, uint32_t Timeout);
#endif

HAL_StatusTypeDef HAL_HASH_Init(HASH_HandleTypeDef *hhash);
HAL_StatusTypeDef HAL_HASH_DeInit(HASH_HandleTypeDef *hhash);

/* Test controls and observations. */
typedef struct {
    bool fail_init;
    uint32_t fail_accumulate_call; /* 1-based call number to fail; 0 = never */
    bool fail_last;
    uint32_t init_calls;
    uint32_t deinit_calls;
    uint32_t accumulate_calls;
    uint32_t last_calls;
    uint32_t bad_size_calls;      /* accumulate sizes not a multiple of 4 */
    uint32_t partial_block_calls; /* accumulate sizes not whole 64-byte blocks */
    uint32_t unaligned_calls;     /* accumulate input not word aligned */
    uint64_t accumulated_bytes;
    uint32_t calls_while_idle;    /* accumulate/last without a successful init */
    uint32_t last_timeout;
} fake_hash_state_t;

extern fake_hash_state_t fake_hash;
void fake_hash_reset(void);
