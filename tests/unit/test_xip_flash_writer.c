/*
 * XIP flash writer: slice scheduler, page programming and storage driver
 * against a fake HyperFlash that models erase progress, suspend/resume and
 * status errors. Every device hook asserts it runs inside the critical
 * section with the flash unmapped; the yield hook asserts the opposite.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define FAKE_BASE 0x90000000u
#define FAKE_SIZE 0x10000u
#define FAKE_SECTOR 0x1000u
#define FAKE_PAGE 512u
#define FAKE_ECC 16u

static uint8_t fake_flash[FAKE_SIZE];
#define LAUNCHCORE_XIP_MMAP_PTR(addr) ((const void *)&fake_flash[(uint32_t)(addr) - FAKE_BASE])

#include "../../update_lib/src/xip_flash_writer.c"

/* ------------------------------------------------------------ fake platform */

static struct {
    int in_crit;
    int mmap;
    unsigned crit_enters, crit_exits, mmap_exits, mmap_enters;
    uint32_t cycles, cycle_step;
    uint32_t millis, millis_step;
    unsigned yields, counter_inits;
    unsigned dcache_calls;
    uint32_t dcache_addr[64], dcache_len[64];

    /* erase model */
    int erase_active, erase_suspended;
    uint32_t erase_offset;
    uint32_t polls_per_erase, polls_left;
    uint16_t finish_bits;      /* error bits reported when the erase completes */
    int finish_on_suspend;     /* erase completes while the suspend is issued */
    uint16_t suspend_bits;     /* extra bits reported after a suspend */
    unsigned erase_starts, suspends, resumes, clears, status_reads;

    /* program model */
    launchcore_xip_status_t program_result;
    int corrupt_program;       /* flip a bit in what lands in flash */
    unsigned programs;
    uint32_t program_off[256], program_len[256];
} f;

static void reset_fake(void)
{
    memset(&f, 0, sizeof(f));
    f.mmap = 1;
    f.cycle_step = 100u;
    f.millis_step = 1u;
    f.program_result = LAUNCHCORE_XIP_OK;
    memset(fake_flash, 0xFF, sizeof(fake_flash));
}

static void in_device(void)
{
    assert(f.in_crit == 1);
    assert(f.mmap == 0);
}

uint32_t launchcore_xip_crit_enter(void)
{
    assert(f.in_crit == 0);
    f.in_crit = 1;
    f.crit_enters++;
    return 0u;
}

void launchcore_xip_crit_exit(uint32_t state)
{
    assert(state == 0u);
    assert(f.in_crit == 1);
    assert(f.mmap == 1); /* never return to XIP code unmapped */
    f.in_crit = 0;
    f.crit_exits++;
}

uint32_t launchcore_xip_cycles(void)
{
    f.cycles += f.cycle_step;
    return f.cycles;
}

void launchcore_xip_dev_enter_mmap(void)
{
    assert(f.in_crit == 1);
    f.mmap = 1;
    f.mmap_enters++;
}

void launchcore_xip_dev_exit_mmap(void)
{
    assert(f.in_crit == 1);
    f.mmap = 0;
    f.mmap_exits++;
}

uint16_t launchcore_xip_dev_read_status(void)
{
    in_device();
    f.status_reads++;
    if (f.erase_active && !f.erase_suspended) {
        if (f.polls_left > 0u) f.polls_left--;
        if (f.polls_left == 0u) {
            f.erase_active = 0;
            return (uint16_t)(LAUNCHCORE_XIP_SR_DRB | f.finish_bits);
        }
        return 0u;
    }
    return LAUNCHCORE_XIP_SR_DRB;
}

void launchcore_xip_dev_clear_status(void)
{
    in_device();
    f.clears++;
}

launchcore_xip_status_t launchcore_xip_dev_wait_ready(uint32_t timeout_cycles, uint16_t *status_out)
{
    in_device();
    assert(timeout_cycles == 0u); /* the suspend wait is unbounded */
    uint16_t sr = LAUNCHCORE_XIP_SR_DRB | f.suspend_bits;
    if (f.erase_suspended) sr |= LAUNCHCORE_XIP_SR_ESSB;
    *status_out = sr;
    return LAUNCHCORE_XIP_OK;
}

void launchcore_xip_dev_erase_start(uint32_t offset)
{
    in_device();
    assert(!f.erase_active && !f.erase_suspended);
    f.erase_starts++;
    f.erase_offset = offset;
    f.erase_active = 1;
    f.polls_left = f.polls_per_erase;
}

void launchcore_xip_dev_erase_suspend(void)
{
    in_device();
    assert(f.erase_active && !f.erase_suspended);
    f.suspends++;
    if (f.finish_on_suspend) {
        f.erase_active = 0;
        return;
    }
    f.erase_suspended = 1;
}

void launchcore_xip_dev_erase_resume(void)
{
    in_device();
    assert(f.erase_suspended);
    f.erase_suspended = 0;
    f.resumes++;
}

launchcore_xip_status_t launchcore_xip_dev_program_page(uint32_t offset, const uint8_t *data, uint32_t len)
{
    in_device();
    assert(len != 0u && len % FAKE_ECC == 0u && offset % FAKE_ECC == 0u);
    assert(offset / FAKE_PAGE == (offset + len - 1u) / FAKE_PAGE);
    assert(offset + len <= FAKE_SIZE);
    f.program_off[f.programs] = offset;
    f.program_len[f.programs] = len;
    f.programs++;
    if (f.program_result != LAUNCHCORE_XIP_OK) return f.program_result;
    for (uint32_t i = 0; i < len; ++i) fake_flash[offset + i] &= data[i];
    if (f.corrupt_program) fake_flash[offset] ^= 0x01u;
    return LAUNCHCORE_XIP_OK;
}

void launchcore_xip_cycle_counter_init(void)
{
    f.counter_inits++;
}

uint32_t launchcore_xip_cpu_hz(void)
{
    return 1000000u; /* 1 cycle per microsecond: default slice budget 2000 cycles */
}

uint32_t launchcore_xip_millis(void)
{
    f.millis += f.millis_step;
    return f.millis;
}

void launchcore_xip_dcache_invalidate(uint32_t addr, uint32_t len)
{
    assert(f.in_crit == 0);
    if (f.dcache_calls < 64u) {
        f.dcache_addr[f.dcache_calls] = addr;
        f.dcache_len[f.dcache_calls] = len;
    }
    f.dcache_calls++;
}

void launchcore_xip_yield(void)
{
    assert(f.in_crit == 0);
    assert(f.mmap == 1);
    f.yields++;
}

/* ------------------------------------------------------------ helpers */

static const launchcore_storage_layout_t layout = {
    .slot_a_base = FAKE_BASE + 0x2000u,
    .slot_a_size = 0x4000u,
    .slot_b_base = FAKE_BASE + 0x8000u,
    .slot_b_size = 0x4000u,
    .slot_erase_size = FAKE_SECTOR,
    .supports_xip = true,
};

static launchcore_xip_writer_config_t config(void)
{
    launchcore_xip_writer_config_t c = {
        .flash_base = FAKE_BASE,
        .flash_size = FAKE_SIZE,
        .sector_bytes = FAKE_SECTOR,
        .page_bytes = FAKE_PAGE,
        .ecc_unit_bytes = FAKE_ECC,
    };
    return c;
}

static void arm(const launchcore_storage_layout_t *l)
{
    reset_fake();
    memset(&s_stats, 0, sizeof(s_stats));
    s_erase_slices_max = 0u;
    launchcore_xip_writer_config_t c = config();
    c.layout = l;
    assert(launchcore_xip_writer_init(&c));
    assert(f.counter_inits == 1u);
}

static void assert_balanced(void)
{
    assert(f.in_crit == 0 && f.mmap == 1);
    assert(f.crit_enters == f.crit_exits);
    assert(f.mmap_exits == f.mmap_enters);
}

/* ------------------------------------------------------------ tests */

static void test_init_validation(void)
{
    reset_fake();
    launchcore_xip_writer_deinit();
    assert(!launchcore_xip_flash_available());
    uint8_t b[16] = {0};
    assert(launchcore_xip_flash_erase_sector(0u) == -1);
    assert(launchcore_xip_flash_program(0u, b, 16u) == -1);
    assert(launchcore_xip_flash_read(0u, b, 16u) == -1);
    assert(launchcore_xip_flash_enable_mmap() == -1);
    assert(launchcore_xip_flash_storage_driver.init() == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(launchcore_xip_flash_storage_driver.write(FAKE_BASE, b, 16u) == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(f.crit_enters == 0u);

    assert(!launchcore_xip_writer_init(NULL));
    launchcore_xip_writer_config_t c = config();
    c.page_bytes = LAUNCHCORE_XIP_MAX_PAGE_BYTES * 2u;
    assert(!launchcore_xip_writer_init(&c));
    c = config();
    c.ecc_unit_bytes = 12u;
    assert(!launchcore_xip_writer_init(&c));
    c = config();
    c.flash_base = 0xFFFF0000u;
    c.flash_size = 0x20000u;
    assert(!launchcore_xip_writer_init(&c));
    assert(!launchcore_xip_flash_available());

    c = config();
    assert(launchcore_xip_writer_init(&c));
    assert(s_cfg.erase_slice_us == 2000u && s_cfg.erase_timeout_ms == 12000u);
    assert(launchcore_xip_flash_available());
    assert(launchcore_xip_flash_enable_mmap() == 0);
}

static void test_erase_single_slice(void)
{
    arm(NULL);
    f.polls_per_erase = 3u;
    assert(launchcore_xip_flash_erase_sector(0x3000u) == 0);
    assert(f.erase_starts == 1u && f.erase_offset == 0x3000u);
    assert(f.suspends == 0u && f.resumes == 0u && f.yields == 0u);
    assert(f.crit_enters == 1u);
    assert_balanced();
    assert(s_stats.sectors_erased == 1u && s_stats.erase_slices_max == 1u);
}

static void test_erase_multiple_slices(void)
{
    arm(NULL);
    /* 2000-cycle budget at 100 cycles per counter read: ~20 polls per slice. */
    f.polls_per_erase = 95u;
    assert(launchcore_xip_flash_erase_sector(0x1000u) == 0);
    assert(f.erase_starts == 1u);
    assert(f.suspends >= 4u);
    assert(f.resumes == f.suspends);
    assert(f.yields == f.suspends);
    assert(f.crit_enters == f.suspends + 1u); /* one critical section per slice */
    assert_balanced();
    assert(s_stats.erase_slices_max == f.suspends + 1u);
    const uint32_t first_max = s_stats.erase_slices_max;

    /* The maximum is sticky across a shorter erase. */
    f.polls_per_erase = 2u;
    f.suspends = f.resumes = f.yields = 0u;
    assert(launchcore_xip_flash_erase_sector(0x2000u) == 0);
    assert(f.suspends == 0u);
    assert(s_stats.erase_slices_max == first_max && s_stats.sectors_erased == 2u);
}

static void test_erase_slice_budget_follows_config(void)
{
    arm(NULL);
    launchcore_xip_writer_config_t c = config();
    c.erase_slice_us = 500u; /* 500 cycles: ~5 polls per slice */
    assert(launchcore_xip_writer_init(&c));
    f.polls_per_erase = 95u;
    assert(launchcore_xip_flash_erase_sector(0u) == 0);
    assert(f.suspends >= 15u);
    assert_balanced();
}

static void test_erase_cycle_counter_wrap(void)
{
    arm(NULL);
    f.cycles = UINT32_MAX - 250u;
    f.polls_per_erase = 30u;
    assert(launchcore_xip_flash_erase_sector(0u) == 0);
    assert(f.suspends == 1u); /* a wrap does not end or stretch the slice */
    assert_balanced();
}

static void test_erase_error_while_polling(void)
{
    arm(NULL);
    f.polls_per_erase = 3u;
    f.finish_bits = LAUNCHCORE_XIP_SR_ESB;
    assert(launchcore_xip_flash_erase_sector(0u) == -1);
    assert(f.clears == 1u);
    assert_balanced();

    arm(NULL);
    f.polls_per_erase = 50u; /* fails in a later slice */
    f.finish_bits = LAUNCHCORE_XIP_SR_SLSB;
    assert(launchcore_xip_flash_erase_sector(0u) == -1);
    assert(f.clears == 1u && f.resumes >= 1u);
    assert(s_stats.sectors_erased == 1u); /* counted as H7 does: an erase attempt that ended */
    assert_balanced();
}

static void test_erase_error_after_suspend(void)
{
    arm(NULL);
    f.polls_per_erase = 1000u;
    f.finish_on_suspend = 1;
    f.suspend_bits = LAUNCHCORE_XIP_SR_ESB;
    assert(launchcore_xip_flash_erase_sector(0u) == -1);
    assert(f.suspends == 1u && f.resumes == 0u && f.clears == 1u);
    assert_balanced();
}

static void test_erase_finishes_before_suspend(void)
{
    arm(NULL);
    f.polls_per_erase = 1000u;
    f.finish_on_suspend = 1;
    assert(launchcore_xip_flash_erase_sector(0u) == 0);
    assert(f.suspends == 1u && f.resumes == 0u && f.yields == 0u && f.clears == 0u);
    assert_balanced();
}

static void test_erase_timeout_leaves_suspended(void)
{
    arm(NULL);
    f.polls_per_erase = 0xFFFFFFFFu;
    f.millis_step = 1000u; /* 12 s timeout after ~12 slices */
    assert(launchcore_xip_flash_erase_sector(0u) == -1);
    assert(f.erase_suspended == 1);
    assert(f.resumes + 1u == f.suspends);
    assert(f.yields == f.suspends);
    assert(s_stats.erase_timeouts == 1u && s_stats.sectors_erased == 0u);
    assert_balanced();
}

static void test_program_padding_and_errors(void)
{
    arm(NULL);
    uint8_t data[FAKE_PAGE + 1u];
    for (uint32_t i = 0; i < sizeof(data); ++i) data[i] = (uint8_t)(i * 7u + 1u);

    assert(launchcore_xip_flash_program(0x100u, data, 21u) == 0);
    assert(f.programs == 1u && f.program_off[0] == 0x100u && f.program_len[0] == 32u);
    assert(memcmp(&fake_flash[0x100u], data, 21u) == 0);
    for (uint32_t i = 21u; i < 32u; ++i) assert(fake_flash[0x100u + i] == 0xFFu);
    assert(f.crit_enters == 1u);
    assert_balanced();
    assert(s_stats.pages_programmed == 1u);

    assert(launchcore_xip_flash_program(0x200u, data, FAKE_PAGE) == 0);
    assert(f.program_len[1] == FAKE_PAGE);
    assert(launchcore_xip_flash_program(0u, data, FAKE_PAGE + 1u) == -1);
    assert(launchcore_xip_flash_program(0u, data, 0u) == -1);
    assert(launchcore_xip_flash_program(0u, NULL, 16u) == -1);
    assert(f.programs == 2u);

    f.program_result = LAUNCHCORE_XIP_ERR_PROGRAM;
    assert(launchcore_xip_flash_program(0x400u, data, 16u) == -1);
    assert(s_stats.program_errors == 1u && s_stats.pages_programmed == 2u);
    assert_balanced();

    uint8_t back[21];
    assert(launchcore_xip_flash_read(0x100u, back, sizeof(back)) == 0);
    assert(memcmp(back, data, sizeof(back)) == 0);
}

static void test_driver_write_splits_pages_and_verifies(void)
{
    arm(&layout);
    const launchcore_storage_driver_t *d = &launchcore_xip_flash_storage_driver;
    assert(d->init() == LAUNCHCORE_STORAGE_OK);
    assert(d->layout() == &layout);
    assert(d->enable_memory_mapped() == LAUNCHCORE_STORAGE_OK);

    uint8_t data[1300];
    for (uint32_t i = 0; i < sizeof(data); ++i) data[i] = (uint8_t)(i ^ 0x5Au);
    const uint32_t addr = layout.slot_b_base + 0x1F0u; /* 16 B short of a page boundary */
    assert(d->write(addr, data, sizeof(data)) == LAUNCHCORE_STORAGE_OK);
    /* 16 + 512 + 512 + 260 (padded to 272) */
    assert(f.programs == 4u);
    assert(f.program_len[0] == 16u && f.program_len[1] == 512u && f.program_len[2] == 512u &&
           f.program_len[3] == 272u);
    assert(f.program_off[1] == 0x8200u);
    assert(f.crit_enters == 4u);
    assert(f.dcache_calls == 1u && f.dcache_addr[0] == addr && f.dcache_len[0] == sizeof(data));
    uint8_t back[sizeof(data)];
    assert(d->read(addr, back, sizeof(back)) == LAUNCHCORE_STORAGE_OK);
    assert(memcmp(back, data, sizeof(data)) == 0);
    assert_balanced();

    f.corrupt_program = 1;
    assert(d->write(layout.slot_b_base + 0x1000u, data, 64u) == LAUNCHCORE_STORAGE_ERR_VERIFY);
    f.corrupt_program = 0;
    f.program_result = LAUNCHCORE_XIP_ERR_PROGRAM;
    assert(d->write(layout.slot_b_base + 0x1400u, data, 64u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    f.program_result = LAUNCHCORE_XIP_OK;

    /* Range rules: ECC-unit alignment, slot windows, device window. */
    assert(d->write(addr + 8u, data, 16u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(FAKE_BASE, data, 16u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(layout.slot_a_base + layout.slot_a_size - 16u, data, 32u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(addr, NULL, 16u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->read(FAKE_BASE + FAKE_SIZE - 4u, back, 8u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->is_executable_addr(layout.slot_a_base + 0x400u));
    assert(!d->is_executable_addr(FAKE_BASE));
}

static void test_driver_erase(void)
{
    arm(&layout);
    const launchcore_storage_driver_t *d = &launchcore_xip_flash_storage_driver;
    f.polls_per_erase = 3u;
    assert(d->erase(layout.slot_a_base, 3u * FAKE_SECTOR) == LAUNCHCORE_STORAGE_OK);
    assert(f.erase_starts == 3u && f.erase_offset == 0x4000u);
    assert(f.dcache_calls == 3u);
    for (unsigned i = 0; i < 3u; ++i) {
        assert(f.dcache_addr[i] == layout.slot_a_base + i * FAKE_SECTOR);
        assert(f.dcache_len[i] == FAKE_SECTOR);
    }
    assert(d->erase(layout.slot_a_base + 16u, FAKE_SECTOR) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(layout.slot_a_base, FAKE_SECTOR / 2u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(FAKE_BASE, FAKE_SECTOR) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(layout.slot_a_base, 0u) == LAUNCHCORE_STORAGE_ERR_RANGE);

    /* A failing sector stops the erase without invalidating it. */
    f.finish_bits = LAUNCHCORE_XIP_SR_ESB;
    f.dcache_calls = 0u;
    assert(d->erase(layout.slot_b_base, 2u * FAKE_SECTOR) == LAUNCHCORE_STORAGE_ERR_ERASE);
    assert(f.dcache_calls == 0u);
    assert_balanced();

    /* Without a layout the whole device window is writable. */
    arm(NULL);
    f.polls_per_erase = 1u;
    assert(d->erase(FAKE_BASE, FAKE_SECTOR) == LAUNCHCORE_STORAGE_OK);
    assert(d->layout() != NULL && d->layout()->slot_a_size == 0u);
}

int main(void)
{
    test_init_validation();
    test_erase_single_slice();
    test_erase_multiple_slices();
    test_erase_slice_budget_follows_config();
    test_erase_cycle_counter_wrap();
    test_erase_error_while_polling();
    test_erase_error_after_suspend();
    test_erase_finishes_before_suspend();
    test_erase_timeout_leaves_suspended();
    test_program_padding_and_errors();
    test_driver_write_splits_pages_and_verifies();
    test_driver_erase();
    puts("xip flash writer tests passed");
    return 0;
}
