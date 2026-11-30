/* STM32H7 internal flash storage backend; see launchcore/drivers/stm32h7_flash.h. */
#include "launchcore/drivers/stm32h7_flash.h"

#include <string.h>

static const launchcore_stm32h7_flash_config_t *s_cfg;

bool launchcore_stm32h7_flash_erase_plan(const launchcore_stm32h7_flash_config_t *cfg,
                                         uint32_t addr, uint32_t len, uint32_t *first_sector,
                                         uint32_t *sector_count)
{
    if (cfg == NULL || cfg->sector_bytes == 0u || len == 0u || addr < cfg->base ||
        (addr - cfg->base) % cfg->sector_bytes != 0u || len % cfg->sector_bytes != 0u)
        return false;
    const launchcore_region_t bank = {cfg->base, cfg->size};
    if (!launchcore_region_contains(&bank, addr, len) ||
        !launchcore_regions_contain(cfg->writable, cfg->writable_count, addr, len))
        return false;
    if (first_sector != NULL) *first_sector = (addr - cfg->base) / cfg->sector_bytes;
    if (sector_count != NULL) *sector_count = len / cfg->sector_bytes;
    return true;
}

bool launchcore_stm32h7_flash_write_ok(const launchcore_stm32h7_flash_config_t *cfg,
                                       uint32_t addr, uint32_t len)
{
    if (cfg == NULL || len == 0u || cfg->write_bytes == 0u ||
        cfg->write_bytes > LAUNCHCORE_STM32H7_FLASH_WORD_BYTES || (cfg->write_bytes % 4u) != 0u ||
        (addr % cfg->write_bytes) != 0u)
        return false;
    const launchcore_region_t bank = {cfg->base, cfg->size};
    return launchcore_region_contains(&bank, addr, len) &&
           launchcore_regions_contain(cfg->writable, cfg->writable_count, addr, len);
}

uint32_t launchcore_stm32h7_flash_fill_word(uint32_t word[LAUNCHCORE_STM32H7_FLASH_WORD_BYTES / 4u],
                                            uint32_t write_bytes, const uint8_t *src,
                                            uint32_t remaining)
{
    memset(word, 0xFF, LAUNCHCORE_STM32H7_FLASH_WORD_BYTES);
    const uint32_t take = remaining > write_bytes ? write_bytes : remaining;
    memcpy(word, src, take);
    return take;
}

void launchcore_stm32h7_flash_configure(const launchcore_stm32h7_flash_config_t *cfg)
{
    s_cfg = cfg;
}

static void invalidate(uint32_t addr, uint32_t len)
{
    if (s_cfg->invalidate_dcache != NULL) s_cfg->invalidate_dcache(addr, len);
}

static launchcore_storage_status_t init(void)
{
    return s_cfg != NULL ? LAUNCHCORE_STORAGE_OK : LAUNCHCORE_STORAGE_ERR_INIT;
}

/* storage_board.c internal_erase (HAL_FLASHEx_Erase, sectors, bank 1,
 * FLASH_VOLTAGE_RANGE_3). */
static launchcore_storage_status_t erase(uint32_t a, uint32_t n)
{
    if (s_cfg == NULL) return LAUNCHCORE_STORAGE_ERR_INIT;
    uint32_t first;
    uint32_t count;
    if (!launchcore_stm32h7_flash_erase_plan(s_cfg, a, n, &first, &count))
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (!launchcore_stm32h7_flash_hw_unlock()) return LAUNCHCORE_STORAGE_ERR_ERASE;
    bool ok = true;
    for (uint32_t s = first; s < first + count; ++s) {
        if (s_cfg->feed_watchdog != NULL) s_cfg->feed_watchdog();
        if (!launchcore_stm32h7_flash_hw_erase_sector(s)) {
            ok = false;
            break;
        }
    }
    launchcore_stm32h7_flash_hw_lock();
    invalidate(a, n);
    return ok ? LAUNCHCORE_STORAGE_OK : LAUNCHCORE_STORAGE_ERR_ERASE;
}

static bool verify(uint32_t a, const uint8_t *data, uint32_t n)
{
    uint8_t chunk[64];
    for (uint32_t o = 0; o < n; o += sizeof(chunk)) {
        const uint32_t take = n - o > sizeof(chunk) ? sizeof(chunk) : n - o;
        launchcore_stm32h7_flash_hw_read(a + o, chunk, take);
        if (memcmp(chunk, data + o, take) != 0) return false;
    }
    return true;
}

/* storage_board.c internal_write (HAL_FLASH_Program FLASHWORD per 32 bytes,
 * tail padded with 0xFF, then D-cache invalidate and read-back compare). */
static launchcore_storage_status_t write_data(uint32_t a, const void *data, uint32_t n)
{
    if (s_cfg == NULL) return LAUNCHCORE_STORAGE_ERR_INIT;
    if (data == NULL || !launchcore_stm32h7_flash_write_ok(s_cfg, a, n))
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (!launchcore_stm32h7_flash_hw_unlock()) return LAUNCHCORE_STORAGE_ERR_WRITE;
    const uint8_t *src = data;
    launchcore_storage_status_t s = LAUNCHCORE_STORAGE_OK;
    for (uint32_t o = 0; o < n; o += s_cfg->write_bytes) {
        uint32_t words[LAUNCHCORE_STM32H7_FLASH_WORD_BYTES / 4u] __attribute__((aligned(32)));
        (void)launchcore_stm32h7_flash_fill_word(words, s_cfg->write_bytes, src + o, n - o);
        if (!launchcore_stm32h7_flash_hw_program_word(a + o, words, s_cfg->write_bytes / 4u)) {
            s = LAUNCHCORE_STORAGE_ERR_WRITE;
            break;
        }
    }
    launchcore_stm32h7_flash_hw_lock();
    invalidate(a, n);
    if (s == LAUNCHCORE_STORAGE_OK && !verify(a, src, n)) s = LAUNCHCORE_STORAGE_ERR_VERIFY;
    return s;
}

static launchcore_storage_status_t read_data(uint32_t a, void *data, uint32_t n)
{
    if (s_cfg == NULL) return LAUNCHCORE_STORAGE_ERR_INIT;
    if (data == NULL) return LAUNCHCORE_STORAGE_ERR_RANGE;
    const launchcore_region_t bank = {s_cfg->base, s_cfg->size};
    if (!launchcore_region_contains(&bank, a, n)) return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (n != 0u) launchcore_stm32h7_flash_hw_read(a, data, n);
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t mapped(void)
{
    /* Internal flash is always memory mapped. */
    return s_cfg != NULL ? LAUNCHCORE_STORAGE_OK : LAUNCHCORE_STORAGE_ERR_INIT;
}

static bool executable(uint32_t a)
{
    return s_cfg != NULL &&
           launchcore_regions_contain(s_cfg->executable, s_cfg->executable_count, a, 4u);
}

static const launchcore_storage_layout_t *get_layout(void)
{
    return s_cfg != NULL ? s_cfg->layout : NULL;
}

const launchcore_storage_driver_t launchcore_stm32h7_flash_storage_driver = {
    .init = init,
    .erase = erase,
    .write = write_data,
    .read = read_data,
    .enable_memory_mapped = mapped,
    .is_executable_addr = executable,
    .layout = get_layout,
};
