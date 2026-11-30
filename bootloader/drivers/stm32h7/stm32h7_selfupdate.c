/*
 * STM32H7 single-bank bootloader rewrite, upstreamed from H7-Prototype
 * Bootloader/platform.c ram_rewrite_sector0 / platform_flash_bootloader_image.
 * The register sequence is H7's, split into the ops the portable sequencer
 * (bootloader/drivers/common/selfupdate.c) calls in the same order:
 *
 *   begin          unlock if locked, wait QW (feeding IWDG1), CCR1 = 0x1FEF0000
 *   erase          per sector: CR1 SNB/PSIZE <- sector, x64 | SER; START;
 *                  wait QW (feeding IWDG1); clear SER; fail on SR1 & 0x1FEE0000
 *   program_begin  CR1 |= PG
 *   program_word   8 word stores, DSB, wait QW, fail on SR1 & 0x1FEE0000
 *   end            CR1 &= ~PG; CR1 |= LOCK; ok if no SR1 error bits
 *   invalidate     I-cache invalidate (as H7) + D-cache by address if enabled
 *
 * Everything here that runs after the erase is LAUNCHCORE_RAMFUNC and only
 * touches registers, RAM and the inlined CMSIS cache/reset helpers.
 */
#include "launchcore/drivers/stm32h7_selfupdate.h"

#include "stm32h7xx.h"

#include <stddef.h>

#define SR_ERRORS 0x1FEE0000u   /* H7 Prototype ram_rewrite_sector0 */
#define CCR_CLEAR_ALL 0x1FEF0000u

typedef struct {
    uint32_t base;
    uint32_t first_sector;
    uint32_t sector_count;
    uint32_t size;
} h7_ctx_t;

LAUNCHCORE_RAMFUNC static void feed(void *ctx)
{
    (void)ctx;
    IWDG1->KR = 0xAAAAu;
}

LAUNCHCORE_RAMFUNC static bool op_begin(void *ctx)
{
    (void)ctx;
    FLASH_TypeDef *f = FLASH;
    if ((f->CR1 & FLASH_CR_LOCK) != 0u) {
        f->KEYR1 = 0x45670123u;
        f->KEYR1 = 0xCDEF89ABu;
    }
    while ((f->SR1 & FLASH_SR_QW) != 0u) {
        IWDG1->KR = 0xAAAAu;
    }
    f->CCR1 = CCR_CLEAR_ALL; /* clear all error flags */
    return true;
}

LAUNCHCORE_RAMFUNC static bool op_erase(void *ctx)
{
    const h7_ctx_t *c = ctx;
    FLASH_TypeDef *f = FLASH;
    for (uint32_t s = c->first_sector; s < c->first_sector + c->sector_count; ++s) {
        /* Sector erase, x64 parallelism. */
        f->CR1 = (f->CR1 & ~(FLASH_CR_SNB | FLASH_CR_PSIZE)) | (s << FLASH_CR_SNB_Pos) |
                 (3u << FLASH_CR_PSIZE_Pos) | FLASH_CR_SER;
        f->CR1 |= FLASH_CR_START;
        while ((f->SR1 & FLASH_SR_QW) != 0u) {
            IWDG1->KR = 0xAAAAu;
        }
        f->CR1 &= ~FLASH_CR_SER;
        if ((f->SR1 & SR_ERRORS) != 0u) return false;
    }
    return true;
}

LAUNCHCORE_RAMFUNC static void op_program_begin(void *ctx)
{
    (void)ctx;
    FLASH->CR1 |= FLASH_CR_PG;
}

LAUNCHCORE_RAMFUNC static bool op_program_word(void *ctx, uint32_t offset, const uint32_t *words)
{
    const h7_ctx_t *c = ctx;
    FLASH_TypeDef *f = FLASH;
    volatile uint32_t *dst = (volatile uint32_t *)(c->base + offset);
    for (uint32_t j = 0; j < FLASH_NB_32BITWORD_IN_FLASHWORD; ++j) dst[j] = words[j];
    __DSB();
    while ((f->SR1 & FLASH_SR_QW) != 0u) {
    }
    return (f->SR1 & SR_ERRORS) == 0u;
}

LAUNCHCORE_RAMFUNC static bool op_end(void *ctx)
{
    (void)ctx;
    FLASH_TypeDef *f = FLASH;
    f->CR1 &= ~FLASH_CR_PG;
    f->CR1 |= FLASH_CR_LOCK;
    return (f->SR1 & SR_ERRORS) == 0u;
}

LAUNCHCORE_RAMFUNC static void op_invalidate(void *ctx)
{
    const h7_ctx_t *c = ctx;
    SCB_InvalidateICache();
#if defined(__DCACHE_PRESENT) && (__DCACHE_PRESENT == 1U)
    if ((SCB->CCR & SCB_CCR_DC_Msk) != 0u)
        SCB_InvalidateDCache_by_Addr((void *)c->base, (int32_t)((c->size + 31u) & ~31u));
#else
    (void)c;
#endif
}

LAUNCHCORE_RAMFUNC static void op_reset(void *ctx)
{
    (void)ctx;
    NVIC_SystemReset(); /* CMSIS __STATIC_FORCEINLINE: inlined, no flash call */
}

/* RAM copies: the commit path must not read anything from flash. */
static h7_ctx_t s_ctx;
static launchcore_selfupdate_ops_t s_ops;
static launchcore_selfupdate_plan_t s_plan;

bool launchcore_stm32h7_flash_bootloader_image(const launchcore_stm32h7_selfupdate_config_t *cfg,
                                               uint32_t source_addr, uint32_t image_size)
{
    if (cfg == NULL || cfg->buffer == NULL ||
        (cfg->bootloader.base - FLASH_BANK1_BASE) % FLASH_SECTOR_SIZE != 0u ||
        cfg->bootloader.size == 0u || cfg->bootloader.size % FLASH_SECTOR_SIZE != 0u)
        return false;
    s_plan.target = (const volatile uint8_t *)cfg->bootloader.base;
    s_plan.image = cfg->buffer;
    s_plan.capacity = cfg->bootloader.size;
    s_plan.word_bytes = FLASH_NB_32BITWORD_IN_FLASHWORD * 4u;
    s_plan.attempts = cfg->attempts;
    const launchcore_selfupdate_request_t req = {
        .source_addr = source_addr,
        .source = (const uint8_t *)source_addr,
        .size = image_size,
        .staging = cfg->staging,
        .bootloader = cfg->bootloader,
        .stack = cfg->stack,
        .stack_count = cfg->stack_count,
    };
    if (launchcore_selfupdate_prepare(&req, &s_plan) != LAUNCHCORE_SELFUPDATE_OK) return false;

    s_ctx.base = cfg->bootloader.base;
    s_ctx.first_sector = (cfg->bootloader.base - FLASH_BANK1_BASE) / FLASH_SECTOR_SIZE;
    s_ctx.sector_count = cfg->bootloader.size / FLASH_SECTOR_SIZE;
    s_ctx.size = s_plan.size;
    s_ops.ctx = &s_ctx;
    s_ops.begin = op_begin;
    s_ops.erase = op_erase;
    s_ops.program_begin = op_program_begin;
    s_ops.program_word = op_program_word;
    s_ops.end = op_end;
    s_ops.invalidate = op_invalidate;
    s_ops.feed_watchdog = feed;
    s_ops.reset = op_reset;

    IWDG1->KR = 0xAAAAu; /* platform_feed_watchdog() */
    __disable_irq();
    launchcore_selfupdate_commit(&s_plan, &s_ops);
    for (;;) {
    }
}
