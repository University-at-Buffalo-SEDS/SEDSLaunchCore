/* Blocking HyperFlash storage backend; see launchcore/drivers/hyperflash_storage.h. */
#include "launchcore/drivers/hyperflash_storage.h"

#include "launchcore/drivers/hyperbus.h"

#include <string.h>

static const launchcore_hyperflash_storage_config_t *s_cfg;
static uint8_t s_page[LAUNCHCORE_HYPERFLASH_MAX_PAGE_BYTES] __attribute__((aligned(4)));

bool launchcore_hyperflash_storage_configure(const launchcore_hyperflash_storage_config_t *cfg)
{
    s_cfg = cfg;
    return cfg == NULL || !g_hb_flash.probed ||
           g_hb_flash.params.page_bytes <= LAUNCHCORE_HYPERFLASH_MAX_PAGE_BYTES;
}

static bool ready(void)
{
    return s_cfg != NULL && g_hb_flash.probed &&
           g_hb_flash.params.page_bytes <= LAUNCHCORE_HYPERFLASH_MAX_PAGE_BYTES;
}

static void feed(void)
{
    if (s_cfg->feed_watchdog != NULL) s_cfg->feed_watchdog();
}

static void invalidate(uint32_t addr, uint32_t len)
{
    if (s_cfg->invalidate_dcache != NULL) s_cfg->invalidate_dcache(addr, len);
}

static bool writable(uint32_t a, uint32_t n)
{
    return launchcore_regions_contain(s_cfg->writable, s_cfg->writable_count, a, n);
}

static bool in_device(uint32_t a, uint32_t n)
{
    const launchcore_region_t dev = {s_cfg->base, g_hb_flash.params.size_bytes};
    return launchcore_region_contains(&dev, a, n);
}

/* hyperflash_boot.c hf_read: memory-mapped reads are far faster than
 * indirect ones for validation. */
static void mapped_read(uint32_t offset, void *data, uint32_t len)
{
    if (!hb_flash_is_mmap()) hb_flash_enter_mmap();
    hb_port_flash_mapped_read(offset, data, len);
}

/* hyperflash_boot.c hf_program: one page, padded to whole ECC units. */
static bool program(uint32_t offset, const uint8_t *data, uint32_t len)
{
    const uint32_t unit = g_hb_flash.params.ecc_unit_bytes;
    if (len == 0u || len > g_hb_flash.params.page_bytes) return false;
    const uint32_t padded = hb_ecc_padded_len(len, unit);
    if (padded > sizeof(s_page)) return false;
    memset(s_page, 0xFF, padded);
    memcpy(s_page, data, len);
    hb_flash_exit_mmap();
    return hb_flash_program_page(offset, s_page, padded) == HB_OK;
}

static launchcore_storage_status_t init(void)
{
    return s_cfg != NULL ? LAUNCHCORE_STORAGE_OK : LAUNCHCORE_STORAGE_ERR_INIT;
}

static launchcore_storage_status_t erase(uint32_t a, uint32_t n)
{
    if (s_cfg == NULL) return LAUNCHCORE_STORAGE_ERR_INIT;
    if (!ready()) return LAUNCHCORE_STORAGE_ERR_INIT;
    const uint32_t sector = g_hb_flash.params.sector_bytes;
    if (n == 0u || a < s_cfg->base || (a - s_cfg->base) % sector != 0u || n % sector != 0u ||
        !in_device(a, n) || !writable(a, n))
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    for (uint32_t done = 0; done < n; done += sector) {
        feed();
        const hb_status_t st = hb_flash_erase_sector_blocking(a - s_cfg->base + done);
        feed();
        invalidate(a + done, sector);
        if (st != HB_OK) return LAUNCHCORE_STORAGE_ERR_ERASE;
    }
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t write_data(uint32_t a, const void *data, uint32_t n)
{
    if (s_cfg == NULL) return LAUNCHCORE_STORAGE_ERR_INIT;
    if (data == NULL || n == 0u) return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (!ready()) return LAUNCHCORE_STORAGE_ERR_INIT;
    if ((a % g_hb_flash.params.ecc_unit_bytes) != 0u || !in_device(a, n) || !writable(a, n))
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    const uint8_t *src = data;
    uint32_t off = a - s_cfg->base;
    uint32_t left = n;
    while (left != 0u) {
        const uint32_t take = hb_page_chunk(off, left, g_hb_flash.params.page_bytes);
        if (!program(off, src, take)) return LAUNCHCORE_STORAGE_ERR_WRITE;
        off += take;
        src += take;
        left -= take;
    }
    invalidate(a, n);
    uint8_t check[64];
    for (uint32_t o = 0; o < n; o += sizeof(check)) {
        const uint32_t take = n - o > sizeof(check) ? sizeof(check) : n - o;
        mapped_read(a - s_cfg->base + o, check, take);
        if (memcmp(check, (const uint8_t *)data + o, take) != 0) return LAUNCHCORE_STORAGE_ERR_VERIFY;
    }
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t read_data(uint32_t a, void *data, uint32_t n)
{
    if (s_cfg == NULL) return LAUNCHCORE_STORAGE_ERR_INIT;
    if (data == NULL) return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (!ready()) return LAUNCHCORE_STORAGE_ERR_INIT;
    if (!in_device(a, n)) return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (n != 0u) mapped_read(a - s_cfg->base, data, n);
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t mapped(void)
{
    if (s_cfg == NULL || !g_hb_flash.probed) return LAUNCHCORE_STORAGE_ERR_INIT;
    hb_flash_enter_mmap();
    return LAUNCHCORE_STORAGE_OK;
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

const launchcore_storage_driver_t launchcore_hyperflash_storage_driver = {
    .init = init,
    .erase = erase,
    .write = write_data,
    .read = read_data,
    .enable_memory_mapped = mapped,
    .is_executable_addr = executable,
    .layout = get_layout,
};
