/* Cortex-M7 cache/MPU teardown; see launchcore/drivers/cortex_m7_cache.h. */
#include "launchcore/drivers/cortex_m7_cache.h"

#include <stdint.h>

#if defined(__arm__) || defined(__thumb__)
#include "launchcore/cortex_m.h"

#define SCB_SHCSR (*(volatile uint32_t *)0xE000ED24u)
#define SCB_SHCSR_MEMFAULTENA (1u << 16)
#define SCB_CCR (*(volatile uint32_t *)0xE000ED14u)
#define SCB_CCR_DC (1u << 16)
#define SCB_CCR_IC (1u << 17)
#define SCB_CCSIDR (*(volatile uint32_t *)0xE000ED80u)
#define SCB_CSSELR (*(volatile uint32_t *)0xE000ED84u)
#define SCB_ICIALLU (*(volatile uint32_t *)0xE000EF50u)
#define SCB_DCCISW (*(volatile uint32_t *)0xE000EF74u)
#define MPU_CTRL (*(volatile uint32_t *)0xE000ED94u)
#define MPU_CTRL_ENABLE 1u

static inline void dmb(void)
{
    __asm volatile("dmb 0xF" ::: "memory");
}

void launchcore_cortex_m7_disable_caches(void)
{
    /* SCB_DisableDCache: level 1 data cache, clean+invalidate by set/way. */
    SCB_CSSELR = 0u;
    launchcore_cortex_dsb();
    const uint32_t ccsidr = SCB_CCSIDR;
    SCB_CCR &= ~SCB_CCR_DC;
    launchcore_cortex_dsb();
    uint32_t sets = (ccsidr >> 13) & 0x7FFFu;
    do {
        uint32_t ways = (ccsidr >> 3) & 0x3FFu;
        do {
            SCB_DCCISW = ((sets << 5) & (0x1FFu << 5)) | ((ways << 30) & (3u << 30));
        } while (ways-- != 0u);
    } while (sets-- != 0u);
    launchcore_cortex_dsb();
    launchcore_cortex_isb();

    /* SCB_DisableICache. */
    launchcore_cortex_dsb();
    launchcore_cortex_isb();
    SCB_CCR &= ~SCB_CCR_IC;
    SCB_ICIALLU = 0u;
    launchcore_cortex_dsb();
    launchcore_cortex_isb();
}

void launchcore_cortex_m7_disable_mpu(void)
{
    /* ARM_MPU_Disable. */
    dmb();
    SCB_SHCSR &= ~SCB_SHCSR_MEMFAULTENA;
    MPU_CTRL &= ~MPU_CTRL_ENABLE;
    launchcore_cortex_dsb();
    launchcore_cortex_isb();
}

#else

void launchcore_cortex_m7_disable_caches(void) {}
void launchcore_cortex_m7_disable_mpu(void) {}

#endif

void launchcore_cortex_m7_prepare_jump(void)
{
    launchcore_cortex_m7_disable_caches();
    launchcore_cortex_m7_disable_mpu();
}
