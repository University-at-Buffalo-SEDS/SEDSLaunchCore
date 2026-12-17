/* Copies an image's internal-flash functions into place (launchcore/fast.h). */
#include "launchcore/fast.h"
#include "launchcore/read_guard.h"

#include <string.h>

static void forget_old_code(void)
{
#if defined(__arm__)
    __asm volatile("dsb 0xF" ::: "memory");
    *(volatile uint32_t *)0xE000EF50u = 0u; /* ICIALLU */
    __asm volatile("dsb 0xF\n\tisb 0xF" ::: "memory");
#endif
}

static bool matches(const launchcore_storage_driver_t *driver, uint32_t region, const uint8_t *code, uint32_t size)
{
    uint8_t chunk[128];
    for (uint32_t at = 0u; at < size;) {
        const uint32_t n = size - at < sizeof(chunk) ? size - at : (uint32_t)sizeof(chunk);
        const uint32_t mask = launchcore_read_guard_begin();
        const bool read = driver->read(region + at, chunk, n) == LAUNCHCORE_STORAGE_OK;
        if (!launchcore_read_guard_end(mask) || !read || memcmp(chunk, code + at, n) != 0) return false;
        at += n;
    }
    return true;
}

launchcore_fast_flash_status_t launchcore_fast_flash_install_at(const launchcore_storage_driver_t *driver,
                                                                uint32_t region, uint32_t region_size,
                                                                const void *code, uint32_t code_size)
{
    if (code_size == 0u) return LAUNCHCORE_FAST_FLASH_NONE;
    if (driver == NULL || code_size > region_size) return LAUNCHCORE_FAST_FLASH_FAILED;
    if (matches(driver, region, code, code_size)) return LAUNCHCORE_FAST_FLASH_CURRENT;
    /* Twice: an ECC error seen by the comparison can fail the first erase. */
    for (unsigned attempt = 0u; attempt < 2u; ++attempt) {
        if (driver->erase(region, region_size) != LAUNCHCORE_STORAGE_OK ||
            driver->write(region, code, code_size) != LAUNCHCORE_STORAGE_OK) {
            continue;
        }
        forget_old_code();
        if (matches(driver, region, code, code_size)) return LAUNCHCORE_FAST_FLASH_INSTALLED;
    }
    return LAUNCHCORE_FAST_FLASH_FAILED;
}

#if defined(__arm__)
extern uint8_t __flash_text_start[] __attribute__((weak)), __flash_text_end[] __attribute__((weak));
extern uint8_t __flash_text_load[] __attribute__((weak));
extern uint8_t __flash_text_region_start[] __attribute__((weak)), __flash_text_region_end[] __attribute__((weak));

launchcore_fast_flash_status_t launchcore_fast_flash_install(const launchcore_storage_driver_t *driver)
{
    const uint32_t region = (uint32_t)(uintptr_t)__flash_text_region_start;
    return launchcore_fast_flash_install_at(driver, region, (uint32_t)(uintptr_t)__flash_text_region_end - region,
                                            __flash_text_load,
                                            (uint32_t)(__flash_text_end - __flash_text_start));
}
#endif
