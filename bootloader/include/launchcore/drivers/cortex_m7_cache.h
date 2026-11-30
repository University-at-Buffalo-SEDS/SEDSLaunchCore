#pragma once
/*
 * Cortex-M7 cache/MPU teardown before handing over to an application, with
 * raw SCB/MPU registers (no CMSIS needed), matching CMSIS SCB_DisableDCache,
 * SCB_DisableICache and ARM_MPU_Disable. Implementation:
 * bootloader/drivers/cortex_m/cortex_m7_cache.c. No-op on non-ARM builds.
 *
 * Sequence: D-cache off, then clean+invalidate every set/way; I-cache off and
 * invalidated; MPU disabled (MemManage fault disabled); DSB; ISB. Call from
 * platform_deinit_before_jump() after the last write the application must see.
 */
void launchcore_cortex_m7_disable_caches(void);
void launchcore_cortex_m7_disable_mpu(void);
/* Both of the above: caches first, then the MPU. */
void launchcore_cortex_m7_prepare_jump(void);
