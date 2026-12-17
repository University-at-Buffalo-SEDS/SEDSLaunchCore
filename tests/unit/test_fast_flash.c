/* Installing internal-flash functions (update_lib/src/fast_flash.c). */
#include "launchcore/fast.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define REGION 0x080E0000u
#define SIZE 1024u

static uint8_t flash[SIZE];
static unsigned erases, writes, erase_failures;
static uint32_t stop_after = SIZE; /* power loss after so many bytes */

static launchcore_storage_status_t erase(uint32_t addr, uint32_t len)
{
    assert(addr == REGION && len == SIZE);
    ++erases;
    if (erase_failures != 0u) { --erase_failures; return LAUNCHCORE_STORAGE_ERR_ERASE; }
    memset(flash, 0xFF, sizeof(flash));
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t write(uint32_t addr, const void *data, uint32_t len)
{
    assert(addr == REGION && len % 32u == 0u);
    ++writes;
    for (uint32_t i = 0; i < len; ++i) assert(flash[i] == 0xFFu);
    memcpy(flash, data, len < stop_after ? len : stop_after);
    return len <= stop_after ? LAUNCHCORE_STORAGE_OK : LAUNCHCORE_STORAGE_ERR_WRITE;
}

static launchcore_storage_status_t read(uint32_t addr, void *data, uint32_t len)
{
    assert(addr >= REGION && addr - REGION + len <= SIZE);
    memcpy(data, flash + (addr - REGION), len);
    return LAUNCHCORE_STORAGE_OK;
}

static const launchcore_storage_driver_t driver = {.erase = erase, .write = write, .read = read};

/* The macros work in ordinary code. */
LAUNCHCORE_FAST_CONST uint32_t k_three = 3u;
LAUNCHCORE_FAST_BSS uint32_t s_calls;
LAUNCHCORE_FAST_INLINE uint32_t twice(uint32_t x) { return 2u * x; }
LAUNCHCORE_FAST static uint32_t fast(uint32_t x) { ++s_calls; return twice(x) + k_three; }
LAUNCHCORE_FLASH_FAST static uint32_t flash_fast(uint32_t x) { return x + 1u; }

int main(void)
{
    uint8_t a[640], b[320];
    for (unsigned i = 0; i < sizeof(a); ++i) a[i] = (uint8_t)(i * 7u);
    for (unsigned i = 0; i < sizeof(b); ++i) b[i] = (uint8_t)(i * 11u);
    memset(flash, 0xFF, sizeof(flash));
#define INSTALL(code) launchcore_fast_flash_install_at(&driver, REGION, SIZE, code, sizeof(code))

    assert(launchcore_fast_flash_install_at(&driver, REGION, SIZE, a, 0u) == LAUNCHCORE_FAST_FLASH_NONE);
    assert(erases == 0u);
    assert(INSTALL(a) == LAUNCHCORE_FAST_FLASH_INSTALLED && erases == 1u && memcmp(flash, a, sizeof(a)) == 0);
    /* Later starts leave the flash alone. */
    for (unsigned i = 0; i < 3u; ++i) assert(INSTALL(a) == LAUNCHCORE_FAST_FLASH_CURRENT);
    assert(erases == 1u && writes == 1u);
    /* Another image, and back. */
    assert(INSTALL(b) == LAUNCHCORE_FAST_FLASH_INSTALLED && memcmp(flash, b, sizeof(b)) == 0);
    assert(INSTALL(a) == LAUNCHCORE_FAST_FLASH_INSTALLED && memcmp(flash, a, sizeof(a)) == 0);
    /* Power loss half way: the next start finishes the job. */
    stop_after = 96u;
    assert(INSTALL(b) == LAUNCHCORE_FAST_FLASH_FAILED);
    stop_after = SIZE;
    assert(INSTALL(b) == LAUNCHCORE_FAST_FLASH_INSTALLED && memcmp(flash, b, sizeof(b)) == 0);
    /* One failed erase is tried again, two are not. */
    erase_failures = 1u;
    assert(INSTALL(a) == LAUNCHCORE_FAST_FLASH_INSTALLED);
    erase_failures = 2u;
    assert(INSTALL(b) == LAUNCHCORE_FAST_FLASH_FAILED);
    /* Too large for the region. */
    erases = 0u;
    assert(launchcore_fast_flash_install_at(&driver, REGION, 512u, a, sizeof(a)) == LAUNCHCORE_FAST_FLASH_FAILED);
    assert(erases == 0u);

    assert(fast(4u) == 11u && s_calls == 1u && flash_fast(1u) == 2u);
    puts("fast_flash: ok");
    return 0;
}
