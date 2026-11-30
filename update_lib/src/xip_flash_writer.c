/*
 * Writing the flash the application executes from: page programs and sliced
 * sector erases in short ITCM critical sections (see xip_flash_writer.h).
 *
 * Upstreamed from H7-Prototype App/Src/hyperflash_app.c (ITCM scheduler) and
 * the HyperFlash half of Bootloader/storage_board.c (page split, D-cache
 * invalidation, read-back verify). The device and platform are reached only
 * through the launchcore_xip_* hooks, so this file is host-testable.
 *
 * Compile with -fno-builtin -fno-tree-loop-distribute-patterns: GCC must not
 * turn a loop in a LAUNCHCORE_XIP_FASTCODE function into a libc call.
 */
#include "launchcore/xip_flash_writer.h"

#include <stddef.h>
#include <string.h>

static bool s_ready;
static launchcore_xip_writer_config_t s_cfg;
static uint32_t s_erase_slices_max;
static launchcore_xip_writer_stats_t s_stats;

static bool is_pow2(uint32_t v)
{
    return v != 0u && (v & (v - 1u)) == 0u;
}

bool launchcore_xip_writer_init(const launchcore_xip_writer_config_t *config)
{
    s_ready = false;
    if (config == NULL || config->flash_size == 0u || config->sector_bytes == 0u ||
        config->page_bytes == 0u || config->page_bytes > LAUNCHCORE_XIP_MAX_PAGE_BYTES ||
        !is_pow2(config->ecc_unit_bytes) || config->page_bytes % config->ecc_unit_bytes != 0u ||
        config->flash_size - 1u > UINT32_MAX - config->flash_base)
        return false;
    s_cfg = *config;
    if (s_cfg.erase_slice_us == 0u) s_cfg.erase_slice_us = LAUNCHCORE_XIP_ERASE_SLICE_US;
    if (s_cfg.erase_timeout_ms == 0u) s_cfg.erase_timeout_ms = LAUNCHCORE_XIP_ERASE_TIMEOUT_MS;
    launchcore_xip_cycle_counter_init();
    s_ready = true;
    return true;
}

void launchcore_xip_writer_deinit(void)
{
    s_ready = false;
}

const launchcore_xip_writer_stats_t *launchcore_xip_writer_stats(void)
{
    return &s_stats;
}

bool launchcore_xip_flash_available(void)
{
    return s_ready;
}

/* ------------------------------------------------------------ ITCM side */

LAUNCHCORE_XIP_FASTCODE static launchcore_xip_status_t itcm_program(uint32_t offset, const uint8_t *buf,
                                                                    uint32_t len)
{
    const uint32_t p = launchcore_xip_crit_enter();
    launchcore_xip_dev_exit_mmap();
    const launchcore_xip_status_t st = launchcore_xip_dev_program_page(offset, buf, len);
    launchcore_xip_dev_enter_mmap();
    launchcore_xip_crit_exit(p);
    return st;
}

/* Poll an in-progress erase for at most `budget` cycles; suspend it if it is
 * still running. Called with the flash unmapped and interrupts masked. */
LAUNCHCORE_XIP_FASTCODE static launchcore_xip_status_t erase_slice(uint32_t budget)
{
    const uint32_t start = launchcore_xip_cycles();
    for (;;) {
        const uint16_t sr = launchcore_xip_dev_read_status();
        if ((sr & LAUNCHCORE_XIP_SR_DRB) != 0u) {
            if ((sr & LAUNCHCORE_XIP_SR_ESB) != 0u || (sr & LAUNCHCORE_XIP_SR_SLSB) != 0u) {
                launchcore_xip_dev_clear_status();
                return LAUNCHCORE_XIP_ERR_ERASE;
            }
            return LAUNCHCORE_XIP_OK;
        }
        if (launchcore_xip_cycles() - start > budget) break;
    }
    launchcore_xip_dev_erase_suspend();
    uint16_t sr = 0u;
    /* Never return to XIP code while the device is busy: wait as long as the
     * suspend takes (bounded by the device, normally tens of microseconds). */
    (void)launchcore_xip_dev_wait_ready(0u, &sr);
    if ((sr & LAUNCHCORE_XIP_SR_ESSB) != 0u) return LAUNCHCORE_XIP_BUSY; /* resume later */
    if ((sr & (LAUNCHCORE_XIP_SR_ESB | LAUNCHCORE_XIP_SR_SLSB)) != 0u) {
        launchcore_xip_dev_clear_status();
        return LAUNCHCORE_XIP_ERR_ERASE;
    }
    return LAUNCHCORE_XIP_OK; /* finished before the suspend took effect */
}

LAUNCHCORE_XIP_FASTCODE static launchcore_xip_status_t itcm_erase_first(uint32_t offset, uint32_t budget)
{
    const uint32_t p = launchcore_xip_crit_enter();
    launchcore_xip_dev_exit_mmap();
    launchcore_xip_dev_erase_start(offset);
    const launchcore_xip_status_t st = erase_slice(budget);
    launchcore_xip_dev_enter_mmap();
    launchcore_xip_crit_exit(p);
    return st;
}

LAUNCHCORE_XIP_FASTCODE static launchcore_xip_status_t itcm_erase_resume(uint32_t budget)
{
    const uint32_t p = launchcore_xip_crit_enter();
    launchcore_xip_dev_exit_mmap();
    launchcore_xip_dev_erase_resume();
    const launchcore_xip_status_t st = erase_slice(budget);
    launchcore_xip_dev_enter_mmap();
    launchcore_xip_crit_exit(p);
    return st;
}

/* ------------------------------------------------------------ flash side */

int launchcore_xip_flash_erase_sector(uint32_t offset)
{
    if (!s_ready) return -1;
    const uint32_t per_us = launchcore_xip_cpu_hz() / 1000000u;
    const uint32_t budget = s_cfg.erase_slice_us * per_us;
    const uint32_t t0 = launchcore_xip_millis();
    uint32_t slices = 1u;

    launchcore_xip_status_t st = itcm_erase_first(offset, budget);
    while (st == LAUNCHCORE_XIP_BUSY) {
        launchcore_xip_yield();
        if (launchcore_xip_millis() - t0 > s_cfg.erase_timeout_ms) {
            st = LAUNCHCORE_XIP_ERR_TIMEOUT;
            break;
        }
        st = itcm_erase_resume(budget);
        ++slices;
    }
    if (st == LAUNCHCORE_XIP_ERR_TIMEOUT) {
        /* The erase is left suspended; the next erase command cannot start
         * while one is suspended, so report the failure loudly. */
        s_stats.erase_timeouts++;
        return -1;
    }
    if (slices > s_erase_slices_max) s_erase_slices_max = slices;
    s_stats.erase_slices_max = s_erase_slices_max;
    s_stats.sectors_erased++;
    return st == LAUNCHCORE_XIP_OK ? 0 : -1;
}

int launchcore_xip_flash_program(uint32_t offset, const void *data, uint32_t len)
{
    if (!s_ready || data == NULL || len == 0u || len > s_cfg.page_bytes) return -1;
    /* Copy into RAM first: the source must stay readable while memory-mapped
     * mode is off, and the final ECC unit is padded with 0xFF. */
    uint8_t buf[LAUNCHCORE_XIP_MAX_PAGE_BYTES] __attribute__((aligned(4)));
    const uint32_t padded = (len + s_cfg.ecc_unit_bytes - 1u) & ~(s_cfg.ecc_unit_bytes - 1u);
    if (padded > sizeof(buf)) return -1;
    memset(buf, 0xFF, padded);
    memcpy(buf, data, len);
    const launchcore_xip_status_t st = itcm_program(offset, buf, padded);
    if (st == LAUNCHCORE_XIP_OK) s_stats.pages_programmed++;
    else s_stats.program_errors++;
    return st == LAUNCHCORE_XIP_OK ? 0 : -1;
}

int launchcore_xip_flash_read(uint32_t offset, void *data, uint32_t len)
{
    if (!s_ready) return -1;
    memcpy(data, LAUNCHCORE_XIP_MMAP_PTR(s_cfg.flash_base + offset), len);
    return 0;
}

int launchcore_xip_flash_enable_mmap(void)
{
    return s_ready ? 0 : -1;
}

/* ------------------------------------------------------------ storage driver */

static bool within(uint32_t a, uint32_t n, uint32_t base, uint32_t size)
{
    return n <= size && a >= base && a - base <= size - n;
}

static bool writable(uint32_t a, uint32_t n)
{
    if (!within(a, n, s_cfg.flash_base, s_cfg.flash_size)) return false;
    const launchcore_storage_layout_t *l = s_cfg.layout;
    if (l == NULL) return true;
    return (l->slot_a_size != 0u && within(a, n, l->slot_a_base, l->slot_a_size)) ||
           (l->slot_b_size != 0u && within(a, n, l->slot_b_base, l->slot_b_size));
}

static launchcore_storage_status_t drv_init(void)
{
    return s_ready ? LAUNCHCORE_STORAGE_OK : LAUNCHCORE_STORAGE_ERR_INIT;
}

static launchcore_storage_status_t drv_erase(uint32_t a, uint32_t n)
{
    if (!s_ready) return LAUNCHCORE_STORAGE_ERR_INIT;
    if (n == 0u || (a - s_cfg.flash_base) % s_cfg.sector_bytes != 0u || n % s_cfg.sector_bytes != 0u ||
        !writable(a, n))
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    for (uint32_t o = 0u; o < n; o += s_cfg.sector_bytes) {
        if (launchcore_xip_flash_erase_sector(a - s_cfg.flash_base + o) != 0)
            return LAUNCHCORE_STORAGE_ERR_ERASE;
        launchcore_xip_dcache_invalidate(a + o, s_cfg.sector_bytes);
    }
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t drv_write(uint32_t a, const void *data, uint32_t n)
{
    if (!s_ready) return LAUNCHCORE_STORAGE_ERR_INIT;
    if (data == NULL || n == 0u || (a % s_cfg.ecc_unit_bytes) != 0u || !writable(a, n))
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    const uint8_t *src = data;
    uint32_t off = a - s_cfg.flash_base;
    uint32_t left = n;
    while (left != 0u) {
        const uint32_t page_left = s_cfg.page_bytes - (off % s_cfg.page_bytes);
        const uint32_t take = left < page_left ? left : page_left;
        if (launchcore_xip_flash_program(off, src, take) != 0) return LAUNCHCORE_STORAGE_ERR_WRITE;
        off += take;
        src += take;
        left -= take;
    }
    launchcore_xip_dcache_invalidate(a, n);
    uint8_t check[64];
    for (uint32_t o = 0; o < n; o += sizeof(check)) {
        const uint32_t take = n - o > sizeof(check) ? sizeof(check) : n - o;
        if (launchcore_xip_flash_read(a - s_cfg.flash_base + o, check, take) != 0)
            return LAUNCHCORE_STORAGE_ERR_READ;
        if (memcmp(check, (const uint8_t *)data + o, take) != 0) return LAUNCHCORE_STORAGE_ERR_VERIFY;
    }
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t drv_read(uint32_t a, void *data, uint32_t n)
{
    if (data == NULL || !within(a, n, s_cfg.flash_base, s_cfg.flash_size))
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (!s_ready) return LAUNCHCORE_STORAGE_ERR_INIT;
    return launchcore_xip_flash_read(a - s_cfg.flash_base, data, n) == 0 ? LAUNCHCORE_STORAGE_OK
                                                                         : LAUNCHCORE_STORAGE_ERR_READ;
}

static launchcore_storage_status_t drv_mapped(void)
{
    return launchcore_xip_flash_enable_mmap() == 0 ? LAUNCHCORE_STORAGE_OK : LAUNCHCORE_STORAGE_ERR_INIT;
}

static bool drv_executable(uint32_t a)
{
    return s_ready && writable(a, 4u);
}

static const launchcore_storage_layout_t s_empty_layout;

static const launchcore_storage_layout_t *drv_layout(void)
{
    return s_cfg.layout != NULL ? s_cfg.layout : &s_empty_layout;
}

const launchcore_storage_driver_t launchcore_xip_flash_storage_driver = {
    .init = drv_init,
    .erase = drv_erase,
    .write = drv_write,
    .read = drv_read,
    .enable_memory_mapped = drv_mapped,
    .is_executable_addr = drv_executable,
    .layout = drv_layout,
};
