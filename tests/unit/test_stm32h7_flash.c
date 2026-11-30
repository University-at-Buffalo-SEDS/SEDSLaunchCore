/* STM32H7 internal-flash backend logic against fake register ops. */
#include "launchcore/drivers/stm32h7_flash.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define BASE 0x08000000u
#define SIZE 0x00100000u
#define SECTOR 0x00020000u

static uint8_t flash[SIZE];
static bool locked = true;
static bool fail_unlock, fail_erase, fail_program, corrupt;
static unsigned erases, programs, invalidates, feeds;
static uint32_t erased_sectors[8];

bool launchcore_stm32h7_flash_hw_unlock(void)
{
    if (fail_unlock) return false;
    locked = false;
    return true;
}

void launchcore_stm32h7_flash_hw_lock(void) { locked = true; }

bool launchcore_stm32h7_flash_hw_erase_sector(uint32_t sector)
{
    assert(!locked);
    assert(sector < 8u);
    if (fail_erase) return false;
    memset(&flash[sector * SECTOR], 0xFF, SECTOR);
    erased_sectors[erases++ % 8u] = sector;
    return true;
}

bool launchcore_stm32h7_flash_hw_program_word(uint32_t addr, const uint32_t *words, uint32_t nwords)
{
    assert(!locked);
    assert(nwords == 8u);
    assert(addr % 32u == 0u && addr >= BASE && addr - BASE + 32u <= SIZE);
    if (fail_program) return false;
    const uint8_t *src = (const uint8_t *)words;
    for (unsigned i = 0; i < 32u; ++i) {
        assert(flash[addr - BASE + i] == 0xFFu); /* never programs a word twice */
        flash[addr - BASE + i] = src[i];
    }
    if (corrupt) flash[addr - BASE] ^= 1u;
    programs++;
    return true;
}

void launchcore_stm32h7_flash_hw_read(uint32_t addr, void *data, uint32_t len)
{
    assert(addr >= BASE && addr - BASE + len <= SIZE);
    memcpy(data, &flash[addr - BASE], len);
}

void launchcore_stm32h7_dcache_invalidate(uint32_t addr, uint32_t len) { (void)addr; (void)len; }

static void count_invalidate(uint32_t addr, uint32_t len) { (void)addr; (void)len; invalidates++; }
static void count_feed(void) { feeds++; }

static const launchcore_region_t writable[] = {
    {0x08020000u, 0x20000u}, /* metadata 0 */
    {0x08040000u, 0x20000u}, /* metadata 1 */
    {0x08060000u, 0x40000u}, /* persistent */
    {0x080A0000u, 0x20000u}, /* bootloader staging */
};

static const launchcore_storage_layout_t layout = {.bootloader_base = BASE};

static const launchcore_stm32h7_flash_config_t cfg = {
    LAUNCHCORE_STM32H7_FLASH_GEOMETRY_H735,
    .writable = writable,
    .writable_count = 4u,
    .layout = &layout,
    .feed_watchdog = count_feed,
    .invalidate_dcache = count_invalidate,
};

static void test_plan(void)
{
    uint32_t first = 0, count = 0;
    assert(launchcore_stm32h7_flash_erase_plan(&cfg, 0x08060000u, 0x40000u, &first, &count));
    assert(first == 3u && count == 2u);
    assert(launchcore_stm32h7_flash_erase_plan(&cfg, 0x080A0000u, SECTOR, &first, &count));
    assert(first == 5u && count == 1u);
    /* bootloader sector is write protected */
    assert(!launchcore_stm32h7_flash_erase_plan(&cfg, BASE, SECTOR, NULL, NULL));
    /* reserved sectors 6-7 are not writable */
    assert(!launchcore_stm32h7_flash_erase_plan(&cfg, 0x080C0000u, SECTOR, NULL, NULL));
    /* misaligned / partial / spanning two writable regions / empty / outside bank */
    assert(!launchcore_stm32h7_flash_erase_plan(&cfg, 0x08021000u, SECTOR, NULL, NULL));
    assert(!launchcore_stm32h7_flash_erase_plan(&cfg, 0x08020000u, 0x1000u, NULL, NULL));
    assert(!launchcore_stm32h7_flash_erase_plan(&cfg, 0x08020000u, 2u * SECTOR, NULL, NULL));
    assert(!launchcore_stm32h7_flash_erase_plan(&cfg, 0x08020000u, 0u, NULL, NULL));
    assert(!launchcore_stm32h7_flash_erase_plan(&cfg, 0x07FE0000u, SECTOR, NULL, NULL));
    assert(!launchcore_stm32h7_flash_erase_plan(&cfg, 0xFFFE0000u, SECTOR, NULL, NULL));

    assert(launchcore_stm32h7_flash_write_ok(&cfg, 0x08020000u, 1u));
    assert(launchcore_stm32h7_flash_write_ok(&cfg, 0x0803FFE0u, 32u));
    assert(!launchcore_stm32h7_flash_write_ok(&cfg, 0x0803FFE0u, 33u)); /* past the end of metadata 0 */
    assert(!launchcore_stm32h7_flash_write_ok(&cfg, 0x08020010u, 16u)); /* not flash-word aligned */
    assert(!launchcore_stm32h7_flash_write_ok(&cfg, 0x08000000u, 32u)); /* bootloader */
    assert(!launchcore_stm32h7_flash_write_ok(&cfg, 0x08020000u, 0u));
    assert(!launchcore_stm32h7_flash_write_ok(&cfg, 0xFFFFFFE0u, 64u));

    uint32_t w[8];
    const uint8_t src[40] = {1, 2, 3};
    assert(launchcore_stm32h7_flash_fill_word(w, 32u, src, 40u) == 32u);
    assert(launchcore_stm32h7_flash_fill_word(w, 32u, src, 5u) == 5u);
    const uint8_t *b = (const uint8_t *)w;
    assert(b[0] == 1u && b[2] == 3u && b[4] == 0u && b[5] == 0xFFu && b[31] == 0xFFu);
}

static void test_driver(void)
{
    const launchcore_storage_driver_t *d = &launchcore_stm32h7_flash_storage_driver;
    memset(flash, 0x00, sizeof(flash));
    launchcore_stm32h7_flash_configure(NULL);
    assert(d->init() == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(d->erase(0x08020000u, SECTOR) == LAUNCHCORE_STORAGE_ERR_INIT);
    launchcore_stm32h7_flash_configure(&cfg);
    assert(d->init() == LAUNCHCORE_STORAGE_OK);
    assert(d->layout() == &layout);
    assert(d->enable_memory_mapped() == LAUNCHCORE_STORAGE_OK);
    assert(!d->is_executable_addr(BASE));

    assert(d->erase(BASE, SECTOR) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(0x08060000u, 0x40000u) == LAUNCHCORE_STORAGE_OK);
    assert(erases == 2u && erased_sectors[0] == 3u && erased_sectors[1] == 4u && feeds == 2u);
    assert(locked && invalidates == 1u);
    assert(flash[0x60000u] == 0xFFu && flash[0x9FFFFu] == 0xFFu && flash[0x5FFFFu] == 0x00u);

    uint8_t data[100];
    for (unsigned i = 0; i < sizeof(data); ++i) data[i] = (uint8_t)(i + 1u);
    assert(d->write(0x08060000u, data, sizeof(data)) == LAUNCHCORE_STORAGE_OK);
    assert(programs == 4u); /* 100 bytes -> 4 flash words, tail padded */
    assert(memcmp(&flash[0x60000u], data, sizeof(data)) == 0);
    assert(flash[0x60000u + 100u] == 0xFFu && flash[0x60000u + 127u] == 0xFFu);
    assert(locked);
    assert(d->write(0x08060010u, data, 16u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(0x08060080u, NULL, 16u) == LAUNCHCORE_STORAGE_ERR_RANGE);

    uint8_t back[100];
    assert(d->read(0x08060000u, back, sizeof(back)) == LAUNCHCORE_STORAGE_OK);
    assert(memcmp(back, data, sizeof(back)) == 0);
    assert(d->read(BASE, back, 4u) == LAUNCHCORE_STORAGE_OK); /* reads anywhere in the bank */
    assert(d->read(BASE + SIZE - 2u, back, 4u) == LAUNCHCORE_STORAGE_ERR_RANGE);

    corrupt = true;
    assert(d->write(0x08060080u, data, 32u) == LAUNCHCORE_STORAGE_ERR_VERIFY);
    corrupt = false;
    fail_program = true;
    assert(d->write(0x080600C0u, data, 32u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    assert(locked);
    fail_program = false;
    fail_erase = true;
    assert(d->erase(0x080A0000u, SECTOR) == LAUNCHCORE_STORAGE_ERR_ERASE);
    assert(locked);
    fail_erase = false;
    fail_unlock = true;
    assert(d->erase(0x080A0000u, SECTOR) == LAUNCHCORE_STORAGE_ERR_ERASE);
    assert(d->write(0x080A0000u, data, 32u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    fail_unlock = false;
}

int main(void)
{
    test_plan();
    test_driver();
    puts("stm32h7 flash ok");
    return 0;
}
