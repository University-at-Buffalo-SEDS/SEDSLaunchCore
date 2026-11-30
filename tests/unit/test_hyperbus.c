/*
 * HyperBus driver logic against a simulated S26HL-style HyperFlash and a
 * simulated HyperRAM implementing the hb_port_* hooks.
 */
#include "launchcore/drivers/hyperbus.h"
#include "launchcore/drivers/hyperflash_storage.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ fake flash */

#define FL_SIZE (1024u * 1024u)
#define FL_SECTOR (256u * 1024u)

enum { M_READ, M_ID, M_STATUS, M_WB_COUNT, M_WB_DATA, M_WB_CONFIRM };

static struct {
    /* device truth */
    uint8_t cmd_lo, read_lo;
    bool variable;
    uint8_t tacc;
    uint16_t id[3];
    /* controller config */
    bool ctrl_variable;
    uint8_t ctrl_tacc;
    bool mmap;
    /* state */
    unsigned unlock;     /* 0, 1 (AA seen), 2 (AA 55 seen) */
    bool erase_armed;    /* 80 seen; waiting for second unlock + 30 */
    int mode;
    uint32_t wb_sector_word, wb_words, wb_seen;
    uint16_t status_errors;
    unsigned busy_reads; /* status reads that report not-ready */
    bool never_ready;
    uint32_t cycles;
    unsigned erases, programs;
    uint8_t mem[FL_SIZE];
    uint8_t programmed_units[FL_SIZE / 16u];
    bool double_program;
} F;

static void fake_flash_reset(uint8_t cmd_lo, uint8_t read_lo, bool variable)
{
    memset(&F, 0, sizeof(F));
    F.cmd_lo = cmd_lo;
    F.read_lo = read_lo;
    F.variable = variable;
    F.tacc = 16u;
    F.id[0] = 0x0034u;
    F.id[1] = 0x006Au;
    F.id[2] = 0x001Au;
    memset(F.mem, 0xFF, sizeof(F.mem));
}

static bool latency_ok(void)
{
    return F.ctrl_variable == F.variable && F.ctrl_tacc == F.tacc;
}

static void sector_erase(uint32_t word)
{
    const uint32_t s = (word * 2u) / FL_SECTOR * FL_SECTOR;
    if (s < FL_SIZE) {
        memset(&F.mem[s], 0xFF, FL_SECTOR);
        memset(&F.programmed_units[s / 16u], 0, FL_SECTOR / 16u);
    }
    F.erases++;
}

static void command(uint32_t word, uint16_t v)
{
    if (F.mode == M_WB_COUNT) {
        F.wb_words = (uint32_t)v + 1u;
        F.wb_seen = 0u;
        F.mode = M_WB_DATA;
        return;
    }
    if (F.mode == M_WB_CONFIRM) {
        if (v == 0x29u) F.programs++;
        F.mode = M_READ;
        return;
    }
    if (v == 0xF0u) {
        F.mode = M_READ;
        F.unlock = 0;
        F.erase_armed = false;
        return;
    }
    if (word == 0x555u && v == 0x70u) {
        F.mode = M_STATUS;
        return;
    }
    if (word == 0x555u && v == 0x71u) {
        F.status_errors = 0u;
        return;
    }
    if (F.unlock == 0u && word == 0x555u && v == 0xAAu) {
        F.unlock = 1u;
        return;
    }
    if (F.unlock == 1u && word == 0x2AAu && v == 0x55u) {
        F.unlock = 2u;
        return;
    }
    if (F.unlock == 2u) {
        F.unlock = 0u;
        if (F.erase_armed) {
            F.erase_armed = false;
            if (v == 0x30u) sector_erase(word);
            return;
        }
        if (word == 0x555u && v == 0x90u) {
            F.mode = M_ID;
            return;
        }
        if (word == 0x555u && v == 0x80u) {
            F.erase_armed = true;
            return;
        }
        if (v == 0x25u) {
            F.wb_sector_word = word;
            F.mode = M_WB_COUNT;
            return;
        }
        return;
    }
    F.unlock = 0u;
}

void hb_port_flash_write(uint32_t byte_addr, const uint8_t *data, uint32_t len)
{
    assert(!F.mmap);
    assert(len == 2u);
    if (F.mode == M_WB_DATA) {
        for (uint32_t i = 0; i < 2u; ++i) {
            const uint32_t a = byte_addr + i;
            assert(a < FL_SIZE);
            F.mem[a] &= data[i];
        }
        const uint32_t unit = byte_addr / 16u;
        if (F.programmed_units[unit] == 2u) F.double_program = true;
        F.programmed_units[unit] = 1u;
        if (++F.wb_seen == F.wb_words) {
            /* mark the units written by this buffer as closed */
            F.mode = M_WB_CONFIRM;
        }
        return;
    }
    command(byte_addr / 2u, hb_decode16(data, F.cmd_lo));
}

static void close_units(void)
{
    for (uint32_t i = 0; i < FL_SIZE / 16u; ++i)
        if (F.programmed_units[i] == 1u) F.programmed_units[i] = 2u;
}

void hb_port_flash_read(uint32_t byte_addr, uint8_t *data, uint32_t len)
{
    assert(!F.mmap);
    if (!latency_ok()) {
        for (uint32_t i = 0; i < len; ++i) data[i] = (uint8_t)(0x5Au + i);
        return;
    }
    if (F.mode == M_STATUS) {
        uint16_t sr;
        if (F.never_ready || F.busy_reads != 0u) {
            if (F.busy_reads) F.busy_reads--;
            sr = 0u;
        } else {
            sr = (uint16_t)(HB_SR_DRB | F.status_errors);
        }
        hb_encode16(data, sr, F.read_lo);
        F.mode = M_READ;
        close_units();
        return;
    }
    if (F.mode == M_ID) {
        for (uint32_t i = 0; i + 1u < len; i += 2u) {
            const uint32_t w = (byte_addr + i) / 2u;
            const uint16_t v = (w >= 0x800u && w < 0x803u) ? F.id[w - 0x800u] : 0xFFFFu;
            hb_encode16(&data[i], v, F.read_lo);
        }
        return;
    }
    memcpy(data, &F.mem[byte_addr], len);
}

uint32_t hb_port_flash_set_latency(uint8_t tacc, uint8_t trwr, bool variable_latency)
{
    F.mmap = false;
    F.ctrl_variable = variable_latency;
    F.ctrl_tacc = tacc;
    return ((uint32_t)trwr << 16) | ((uint32_t)tacc << 8) | (variable_latency ? 0u : 1u);
}

void hb_port_flash_enter_mmap(void) { F.mmap = true; }
void hb_port_flash_exit_mmap(void) { F.mmap = false; }
bool hb_port_flash_is_mmap(void) { return F.mmap; }

void hb_port_flash_mapped_read(uint32_t byte_offset, void *data, uint32_t len)
{
    assert(F.mmap);
    assert(byte_offset + len <= FL_SIZE);
    memcpy(data, &F.mem[byte_offset], len);
}

uint32_t hb_port_cycles(void) { return F.cycles += 1000u; }
uint32_t hb_port_cycles_per_us(void) { return 1u; }
void hb_port_cycle_counter_init(void) {}

/* ------------------------------------------------------------ fake RAM */

#define RAM_SIZE (2u * 1024u * 1024u)

static struct {
    uint8_t cmd_lo;
    uint16_t cr0_expected;
    uint16_t cr0;
    uint32_t hlcr;
    bool mmap;
    uint32_t alias_mask;   /* address bits that are connected */
    uint32_t stuck_high;   /* data bits stuck at 1 on 32-bit reads */
    unsigned writes;
    uint8_t *mem;
} R;

static void fake_ram_reset(uint8_t cmd_lo)
{
    free(R.mem);
    memset(&R, 0, sizeof(R));
    R.cmd_lo = cmd_lo;
    R.cr0_expected = 0x8F1Fu;
    R.alias_mask = RAM_SIZE - 1u;
    R.mem = calloc(1, RAM_SIZE);
    assert(R.mem != NULL);
}

static bool ram_works(void)
{
    return R.mmap && R.cr0 == R.cr0_expected && ((R.hlcr >> 8) & 0xFFu) == 6u;
}

uint32_t hb_port_ram_write_register(uint32_t byte_addr, const uint8_t bytes[2], uint8_t tacc,
                                    uint8_t trwr)
{
    R.mmap = false;
    assert(byte_addr == 0x1000u);
    R.cr0 = hb_decode16(bytes, R.cmd_lo);
    R.writes++;
    R.hlcr = ((uint32_t)trwr << 16) | ((uint32_t)tacc << 8) | 1u;
    return R.hlcr;
}

void hb_port_ram_enter_mmap(void) { R.mmap = true; }

void hb_port_ram_write32(uint32_t o, uint32_t v)
{
    if (!ram_works()) return;
    o &= R.alias_mask;
    memcpy(&R.mem[o], &v, 4);
}

uint32_t hb_port_ram_read32(uint32_t o)
{
    if (!ram_works()) return 0xFFFFFFFFu;
    uint32_t v;
    memcpy(&v, &R.mem[o & R.alias_mask], 4);
    return v | R.stuck_high;
}

void hb_port_ram_write8(uint32_t o, uint8_t v)
{
    if (ram_works()) R.mem[o & R.alias_mask] = v;
}

uint8_t hb_port_ram_read8(uint32_t o)
{
    return ram_works() ? R.mem[o & R.alias_mask] : 0xFFu;
}

void hb_port_ram_barrier(void) {}

/* ------------------------------------------------------------ tests */

static hb_flash_params_t test_flash_params(void)
{
    hb_flash_params_t p = HB_FLASH_PARAMS_S26HL512T;
    p.size_bytes = FL_SIZE;
    return p;
}

static void test_pure_helpers(void)
{
    assert(hb_ecc_padded_len(1u, 16u) == 16u);
    assert(hb_ecc_padded_len(16u, 16u) == 16u);
    assert(hb_ecc_padded_len(17u, 16u) == 32u);
    assert(hb_ecc_padded_len(512u, 16u) == 512u);
    assert(hb_page_chunk(0u, 1000u, 512u) == 512u);
    assert(hb_page_chunk(500u, 100u, 512u) == 12u);
    assert(hb_page_chunk(512u, 10u, 512u) == 10u);
    assert(hb_page_range_ok(0u, 512u, 512u));
    assert(!hb_page_range_ok(2u, 512u, 512u));
    assert(!hb_page_range_ok(1u, 2u, 512u));
    assert(!hb_page_range_ok(0u, 3u, 512u));
    assert(!hb_page_range_ok(0u, 0u, 512u));
    uint8_t b[2];
    hb_encode16(b, 0x1234u, 0u);
    assert(b[0] == 0x34u && b[1] == 0x12u && hb_decode16(b, 0u) == 0x1234u);
    hb_encode16(b, 0x1234u, 1u);
    assert(b[0] == 0x12u && b[1] == 0x34u && hb_decode16(b, 1u) == 0x1234u);
}

static void test_probe_all_combinations(void)
{
    const hb_flash_params_t p = test_flash_params();
    for (unsigned c = 0; c < 2u; ++c) {
        for (unsigned r = 0; r < 2u; ++r) {
            for (unsigned v = 0; v < 2u; ++v) {
                fake_flash_reset((uint8_t)c, (uint8_t)r, v != 0u);
                assert(hb_flash_probe(&p) == HB_OK);
                assert(g_hb_flash.probed);
                assert(g_hb_flash.cmd_lo_index == c);
                assert(g_hb_flash.read_lo_index == r);
                assert(g_hb_flash.variable_latency == (v != 0u));
                assert(g_hb_flash.id[0] == 0x0034u && g_hb_flash.id[1] == 0x006Au &&
                       g_hb_flash.id[2] == 0x001Au);
                assert(F.mode == M_READ); /* left ID mode */
            }
        }
    }
}

static void test_probe_defaults_and_rejects(void)
{
    /* NULL selects the S26HL512T defaults. */
    fake_flash_reset(1u, 0u, true);
    assert(hb_flash_probe(NULL) == HB_OK);
    assert(g_hb_flash.params.size_bytes == 0x04000000u);
    assert(g_hb_flash.params.page_bytes == 512u);

    /* A different part (wrong ID) is rejected in every combination. */
    hb_flash_params_t p = test_flash_params();
    fake_flash_reset(0u, 0u, false);
    F.id[2] = 0x001Bu;
    assert(hb_flash_probe(&p) == HB_ERR_PROBE);
    assert(!g_hb_flash.probed);

    /* A wrong latency (device needs another tacc) reads garbage -> reject. */
    fake_flash_reset(0u, 0u, true);
    F.tacc = 12u;
    assert(hb_flash_probe(&p) == HB_ERR_PROBE);
    p.tacc = 12u;
    assert(hb_flash_probe(&p) == HB_OK);

    /* Restricting the tried modes/orders is honoured. */
    p = test_flash_params();
    p.latency_modes = HB_LATENCY_VARIABLE;
    fake_flash_reset(0u, 0u, false);
    assert(hb_flash_probe(&p) == HB_ERR_PROBE);
    p = test_flash_params();
    p.cmd_orders = HB_ORDER_LO1;
    fake_flash_reset(0u, 0u, true);
    assert(hb_flash_probe(&p) == HB_ERR_PROBE);
    p = test_flash_params();
    p.read_orders = HB_ORDER_LO0;
    fake_flash_reset(0u, 1u, true);
    assert(hb_flash_probe(&p) == HB_ERR_PROBE);

    /* Device parameters with another ID word set. */
    p = test_flash_params();
    p.id[0] = 0x0001u;
    p.id[1] = 0x007Eu;
    p.id[2] = 0x0022u;
    fake_flash_reset(1u, 1u, false);
    F.id[0] = 0x0001u;
    F.id[1] = 0x007Eu;
    F.id[2] = 0x0022u;
    assert(hb_flash_probe(&p) == HB_OK);

    /* Invalid geometry. */
    p = test_flash_params();
    p.page_bytes = 0u;
    assert(hb_flash_probe(&p) == HB_ERR_ARG);
}

static void test_program_erase_status(void)
{
    const hb_flash_params_t p = test_flash_params();
    fake_flash_reset(1u, 1u, true);
    assert(hb_flash_probe(&p) == HB_OK);
    uint8_t data[512];
    for (unsigned i = 0; i < sizeof(data); ++i) data[i] = (uint8_t)(i * 7u + 1u);
    assert(hb_flash_program_page(0x1000u, data, sizeof(data)) == HB_OK);
    assert(memcmp(&F.mem[0x1000u], data, sizeof(data)) == 0);
    assert(F.programs == 1u);
    assert(hb_flash_program_page(0x1002u, data, 512u) == HB_ERR_ARG); /* crosses page */
    assert(hb_flash_program_page(0x1001u, data, 2u) == HB_ERR_ARG);

    uint8_t back[16];
    hb_flash_read_indirect(0x1000u, back, sizeof(back));
    assert(memcmp(back, data, sizeof(back)) == 0);

    assert(hb_flash_erase_sector_blocking(0x1000u) == HB_OK);
    assert(F.erases == 1u && F.mem[0x1000u] == 0xFFu);

    /* Status error bits are decoded and cleared. */
    F.status_errors = HB_SR_PSB;
    assert(hb_flash_program_page(0u, data, 16u) == HB_ERR_PROGRAM);
    assert(F.status_errors == 0u);
    F.status_errors = HB_SR_ESB;
    assert(hb_flash_erase_sector_blocking(0u) == HB_ERR_ERASE);
    F.status_errors = HB_SR_SLSB;
    assert(hb_flash_erase_sector_blocking(0u) == HB_ERR_LOCKED);
    F.status_errors = 0u;

    /* Busy then ready; never ready times out. */
    F.busy_reads = 3u;
    assert(hb_flash_erase_sector_blocking(0u) == HB_OK);
    F.never_ready = true;
    assert(hb_flash_program_page(0u, data, 16u) == HB_ERR_TIMEOUT);
    F.never_ready = false;

    /* hb_us_to_cycles saturates. */
    assert(hb_us_to_cycles(10u) == 10u);
}

static void test_adopt(void)
{
    fake_flash_reset(0u, 1u, false);
    memset(&g_hb_flash, 0, sizeof(g_hb_flash));
    hb_flash_adopt(NULL, 0u, 1u, false, 0x12345678u);
    assert(g_hb_flash.probed && g_hb_flash.read_lo_index == 1u && g_hb_flash.hlcr == 0x12345678u);
    F.ctrl_variable = false;
    F.ctrl_tacc = 16u;
    assert((hb_flash_read_status() & HB_SR_DRB) != 0u);
}

/* ------------------------------------------------------------ storage */

#define BASE 0x90000000u

static const launchcore_region_t s_writable[] = {
    {BASE + FL_SECTOR, 2u * FL_SECTOR},
};
static const launchcore_region_t s_exec[] = {
    {BASE + FL_SECTOR + 0x400u, FL_SECTOR - 0x400u},
};
static unsigned s_feeds, s_invalidates;
static void feed(void) { s_feeds++; }
static void inval(uint32_t a, uint32_t n) { (void)a; (void)n; s_invalidates++; }

static const launchcore_hyperflash_storage_config_t s_cfg = {
    .base = BASE,
    .writable = s_writable,
    .writable_count = 1u,
    .executable = s_exec,
    .executable_count = 1u,
    .layout = NULL,
    .feed_watchdog = feed,
    .invalidate_dcache = inval,
};

static void test_storage_backend(void)
{
    const launchcore_storage_driver_t *d = &launchcore_hyperflash_storage_driver;
    const hb_flash_params_t p = test_flash_params();
    fake_flash_reset(1u, 0u, true);
    memset(&g_hb_flash, 0, sizeof(g_hb_flash));
    uint8_t buf[1300];
    for (unsigned i = 0; i < sizeof(buf); ++i) buf[i] = (uint8_t)(i ^ 0x5Au);

    assert(launchcore_hyperflash_storage_configure(NULL));
    assert(d->init() == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(launchcore_hyperflash_storage_configure(&s_cfg));
    assert(d->init() == LAUNCHCORE_STORAGE_OK);
    /* Not probed yet. */
    assert(d->read(BASE, buf, 4u) == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(d->enable_memory_mapped() == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(hb_flash_probe(&p) == HB_OK);

    /* Erase: sector aligned, writable only. */
    assert(d->erase(BASE, FL_SECTOR) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(BASE + FL_SECTOR + 0x1000u, FL_SECTOR) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(BASE + FL_SECTOR, FL_SECTOR - 16u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(BASE + FL_SECTOR, 3u * FL_SECTOR) == LAUNCHCORE_STORAGE_ERR_RANGE);
    s_feeds = 0u;
    assert(d->erase(BASE + FL_SECTOR, 2u * FL_SECTOR) == LAUNCHCORE_STORAGE_OK);
    assert(F.erases == 2u && s_feeds == 4u);

    /* Write: ECC-unit aligned start, page split, tail padded with 0xFF. */
    const uint32_t a = BASE + FL_SECTOR + 0x1F0u; /* 16 bytes before a page boundary */
    assert(d->write(a + 2u, buf, 16u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(BASE + 0x10u, buf, 16u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(a, NULL, 16u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    const unsigned before = F.programs;
    s_invalidates = 0u;
    assert(d->write(a, buf, 1001u) == LAUNCHCORE_STORAGE_OK);
    /* 16 B to the boundary, then 512, 473 -> 3 buffers */
    assert(F.programs - before == 3u);
    assert(s_invalidates == 1u);
    const uint32_t off = a - BASE;
    assert(memcmp(&F.mem[off], buf, 1001u) == 0);
    for (uint32_t i = 1001u; i < 1008u; ++i) assert(F.mem[off + i] == 0xFFu); /* padded */
    assert(!F.double_program);
    /* Verification through the memory-mapped window catches a bad cell. */
    uint8_t got[1001];
    assert(d->read(a, got, sizeof(got)) == LAUNCHCORE_STORAGE_OK);
    assert(memcmp(got, buf, sizeof(got)) == 0);
    assert(F.mmap);
    F.mem[off + 2048u] = 0x00u; /* pre-programmed cell under the next write */
    assert(d->write(a + 2048u - 16u, buf, 32u) == LAUNCHCORE_STORAGE_ERR_VERIFY);
    /* Program failure surfaces as a write error. */
    F.status_errors = HB_SR_PSB;
    assert(d->write(a + 4096u, buf, 16u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    F.status_errors = 0u;

    /* Read range checks: inside device only. */
    assert(d->read(BASE + FL_SIZE - 4u, got, 4u) == LAUNCHCORE_STORAGE_OK);
    assert(d->read(BASE + FL_SIZE - 4u, got, 8u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->read(BASE - 4u, got, 4u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->read(BASE, NULL, 4u) == LAUNCHCORE_STORAGE_ERR_RANGE);

    /* Executable ranges and memory-mapped switch. */
    assert(d->is_executable_addr(BASE + FL_SECTOR + 0x400u));
    assert(!d->is_executable_addr(BASE + FL_SECTOR));
    assert(!d->is_executable_addr(BASE + 2u * FL_SECTOR - 2u));
    hb_flash_exit_mmap();
    assert(d->enable_memory_mapped() == LAUNCHCORE_STORAGE_OK && F.mmap);
    assert(d->layout() == NULL);

    /* Probed page larger than the backend buffer is refused. */
    g_hb_flash.params.page_bytes = 1024u;
    assert(!launchcore_hyperflash_storage_configure(&s_cfg));
    assert(d->write(a, buf, 16u) == LAUNCHCORE_STORAGE_ERR_INIT);
    g_hb_flash.params.page_bytes = 512u;
}

/* ------------------------------------------------------------ RAM */

static hb_ram_params_t test_ram_params(void)
{
    hb_ram_params_t p = HB_RAM_PARAMS_IS66WVH64M8;
    p.size_bytes = RAM_SIZE;
    return p;
}

static void test_ram(void)
{
    hb_ram_params_t p = test_ram_params();
    for (uint8_t lo = 0; lo < 2u; ++lo) {
        fake_ram_reset(lo);
        assert(hb_ram_configure(&p) == HB_OK);
        assert(g_hb_ram.ok && g_hb_ram.cmd_lo_index == lo && g_hb_ram.cr0 == 0x8F1Fu);
        assert(R.writes == (unsigned)lo + 1u); /* lo 0 is tried first */
        assert(R.mmap);
    }
    /* Stuck data bit. */
    fake_ram_reset(0u);
    R.stuck_high = 0x00010000u;
    assert(hb_ram_configure(&p) == HB_ERR_VERIFY);
    assert(!g_hb_ram.ok && R.writes == 2u);
    /* Unconnected address line: 0x100000 aliases 0. */
    fake_ram_reset(1u);
    R.alias_mask = 0x000FFFFFu;
    assert(hb_ram_configure(&p) == HB_ERR_VERIFY);
    /* Device wants another CR0 (e.g. 7-clock latency). */
    fake_ram_reset(0u);
    R.cr0_expected = 0x8F2Fu;
    assert(hb_ram_configure(&p) == HB_ERR_VERIFY);
    p.cr0_value = 0x8F2Fu;
    p.tacc = 6u;
    assert(hb_ram_configure(&p) == HB_OK);
    /* Single order only. */
    p = test_ram_params();
    p.cmd_orders = HB_ORDER_LO0;
    fake_ram_reset(1u);
    assert(hb_ram_configure(&p) == HB_ERR_VERIFY && R.writes == 1u);
    /* Memory test bounds: too small for the lane test. */
    fake_ram_reset(0u);
    assert(!hb_ram_memtest(0x100u));
    free(R.mem);
    R.mem = NULL;
}

int main(void)
{
    test_pure_helpers();
    test_probe_all_combinations();
    test_probe_defaults_and_rejects();
    test_program_erase_status();
    test_adopt();
    test_storage_backend();
    test_ram();
    puts("hyperbus ok");
    return 0;
}
