/*
 * crc32_stm32.c against the register-level CRC-unit model
 * (tests/fixtures/fake_stm32_crc): bit-exact equality with an independent
 * table-driven zlib CRC-32 on known answers, random data at every alignment
 * and random splits; streaming across calls and windows; the unit's state and
 * clock restored for other users; the lock held around every access; the
 * self-test falling back to software on a broken unit and recovering.
 */
#include "launchcore/crc32_stm32.h"
#include "launchcore/image.h"
#include "stm32_crc_mock.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#if FAKE_CRC_H7
#define CLOCK_REG fake_rcc.AHB4ENR
#define CLOCK_BIT RCC_AHB4ENR_CRCEN
#else
#define CLOCK_REG fake_rcc.AHB1ENR
#define CLOCK_BIT RCC_AHB1ENR_CRCEN
#endif

/* Independent reference: table-driven zlib CRC-32. */
static uint32_t table[256];

static void table_init(void)
{
    for (uint32_t n = 0; n < 256u; ++n) {
        uint32_t c = n;
        for (int k = 0; k < 8; ++k) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1u) : c >> 1u;
        table[n] = c;
    }
}

static uint32_t ref_crc(uint32_t crc, const uint8_t *p, size_t len)
{
    crc = ~crc;
    while (len-- != 0u) crc = table[(crc ^ *p++) & 0xFFu] ^ (crc >> 8u);
    return ~crc;
}

static uint32_t rng_state = 0x12345678u;
static uint32_t rng(void)
{
    rng_state ^= rng_state << 13u;
    rng_state ^= rng_state >> 17u;
    rng_state ^= rng_state << 5u;
    return rng_state;
}

static void assert_clean(void)
{
    assert(fake_crc.errors_no_clock == 0u);
    assert(fake_crc.errors_unlocked == 0u);
    assert(fake_crc.errors_undocumented == 0u);
    assert(fake_crc.lock_depth == 0u);
}

/* The model alone reproduces the documented check values, so the backend is
 * tested against the unit's behaviour, not against itself. */
static void test_model_check_values(void)
{
    static const uint8_t check[] = "123456789";
    fake_crc_power_on_reset();
    CLOCK_REG |= CLOCK_BIT;
    fake_crc_cr_write(CRC_CR_RESET); /* reset configuration: CRC-32/MPEG-2 */
    for (size_t i = 0; i < 9u; ++i) fake_crc_dr_write(check[i], 8u);
    assert(fake_crc_dr_read() == 0x0376E6E7u);

    fake_crc_cr_write(CRC_CR_REV_IN_0 | CRC_CR_REV_OUT | CRC_CR_RESET); /* zlib, bytes */
    for (size_t i = 0; i < 9u; ++i) fake_crc_dr_write(check[i], 8u);
    assert(~fake_crc_dr_read() == 0xCBF43926u);

    fake_crc_cr_write(CRC_CR_REV_IN | CRC_CR_REV_OUT | CRC_CR_RESET); /* zlib, LE words */
    fake_crc_dr_write(0x34333231u, 32u);
    fake_crc_dr_write(0x38373635u, 32u);
    fake_crc_cr_write(CRC_CR_REV_IN_0 | CRC_CR_REV_OUT);
    fake_crc_dr_write('9', 8u);
    assert(~fake_crc_dr_read() == 0xCBF43926u);

    fake_crc_cr_write(CRC_CR_POLYSIZE_0 | CRC_CR_RESET); /* 16-bit: CRC-16/CCITT-FALSE */
    fake_crc_pol_write(0x1021u);
    fake_crc_init_write(0xFFFFu);
    fake_crc_cr_write(CRC_CR_POLYSIZE_0 | CRC_CR_RESET);
    for (size_t i = 0; i < 9u; ++i) fake_crc_dr_write(check[i], 8u);
    assert(fake_crc_dr_read() == 0x29B1u);
    assert(fake_crc.errors_undocumented == 0u);
    fake_crc_power_on_reset();
}

static void test_known_answers(void)
{
    static const struct {
        const char *text;
        uint32_t crc;
    } vectors[] = {
        {"", 0x00000000u},
        {"a", 0xE8B7BE43u},
        {"abc", 0x352441C2u},
        {"123456789", 0xCBF43926u},
        {"message digest", 0x20159D7Fu},
        {"The quick brown fox jumps over the lazy dog", 0x414FA339u},
    };
    for (size_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); ++i) {
        assert(launchcore_crc32(vectors[i].text, strlen(vectors[i].text)) == vectors[i].crc);
    }
    assert(launchcore_crc32_hardware_active());
    assert(fake_crc.writes32 > 0u && fake_crc.writes8 > 0u);
    assert(fake_crc.errors_undocumented == 0u);
    assert_clean();
}

static uint8_t buffer[3 * LAUNCHCORE_CRC32_STM32_CHUNK + 64u];

static void test_random_alignments(void)
{
    for (size_t i = 0; i < sizeof(buffer); ++i) buffer[i] = (uint8_t)rng();
    for (unsigned iter = 0; iter < 4000u; ++iter) {
        size_t offset = rng() % 8u;
        size_t len = (iter < 64u) ? iter : rng() % (sizeof(buffer) - 8u);
        uint32_t seed = (iter & 1u) ? rng() : 0u;
        assert(launchcore_crc32_update(seed, buffer + offset, len) == ref_crc(seed, buffer + offset, len));
    }
    /* Uniform inputs and a length that crosses several windows. */
    memset(buffer, 0, sizeof(buffer));
    assert(launchcore_crc32(buffer, sizeof(buffer)) == ref_crc(0u, buffer, sizeof(buffer)));
    memset(buffer, 0xFF, sizeof(buffer));
    assert(launchcore_crc32(buffer + 3, sizeof(buffer) - 5u) == ref_crc(0u, buffer + 3, sizeof(buffer) - 5u));
    assert_clean();
}

static void test_streaming(void)
{
    for (size_t i = 0; i < sizeof(buffer); ++i) buffer[i] = (uint8_t)rng();
    for (unsigned iter = 0; iter < 300u; ++iter) {
        size_t len = rng() % sizeof(buffer);
        uint32_t whole = ref_crc(0u, buffer, len);
        uint32_t crc = 0u;
        size_t pos = 0u;
        while (pos < len) {
            size_t take = (rng() % 3u == 0u) ? rng() % 9u : rng() % (len - pos + 1u);
            if (take > len - pos) take = len - pos;
            crc = launchcore_crc32_update(crc, buffer + pos, take);
            pos += take;
        }
        assert(crc == whole);
    }
    /* Zero length leaves the CRC alone and does not touch the unit. */
    uint32_t writes = fake_crc.writes8 + fake_crc.writes32;
    assert(launchcore_crc32_update(0xDEADBEEFu, buffer, 0u) == 0xDEADBEEFu);
    assert(launchcore_crc32_update(0x12345678u, NULL, 0u) == 0x12345678u);
    assert(fake_crc.writes8 + fake_crc.writes32 == writes);
    assert_clean();
}

/* An application configured the unit for CRC-16 and is half way through an
 * accumulation; LaunchCore runs in between and the application's next
 * results are unchanged. */
static void test_foreign_state_restored(void)
{
    static const uint8_t app_data[] = {0x31, 0x32, 0x33, 0x34, 0x35};
    fake_crc.require_lock = false;
    CLOCK_REG |= CLOCK_BIT;
    fake_crc_pol_write(0x8005u);
    fake_crc_init_write(0x1D0Fu);
    uint32_t app_cr = CRC_CR_POLYSIZE_0 | CRC_CR_REV_IN_0 | CRC_CR_REV_OUT;
    fake_crc_cr_write(app_cr | CRC_CR_RESET);
    fake_crc_dr_write(app_data[0], 8u);
    fake_crc_dr_write(app_data[1], 8u);
    uint32_t reg = fake_crc.reg;

    fake_crc.require_lock = true;
    assert(launchcore_crc32(buffer, 777u) == ref_crc(0u, buffer, 777u));
    assert(fake_crc.cr == app_cr && fake_crc.pol == 0x8005u && fake_crc.init == 0x1D0Fu);
    assert(fake_crc.reg == reg);
    assert((CLOCK_REG & CLOCK_BIT) != 0u);
    assert_clean();

    /* Reference: the same application sequence without LaunchCore. */
    fake_crc.require_lock = false;
    fake_crc_dr_write(app_data[2], 8u);
    uint32_t with_launchcore = fake_crc_dr_read();
    fake_crc_cr_write(app_cr | CRC_CR_RESET);
    for (size_t i = 0; i < 3u; ++i) fake_crc_dr_write(app_data[i], 8u);
    assert(fake_crc_dr_read() == with_launchcore);

    /* A unit whose clock was off is left off, its registers as they were. */
    fake_crc_power_on_reset();
    fake_crc.require_lock = true;
    assert(launchcore_crc32(buffer, 100u) == ref_crc(0u, buffer, 100u));
    assert((CLOCK_REG & CLOCK_BIT) == 0u);
    assert(fake_crc.cr == 0u && fake_crc.pol == 0x04C11DB7u && fake_crc.init == 0xFFFFFFFFu);
    assert(fake_crc.reg == 0xFFFFFFFFu);
    assert_clean();
}

static void test_lock(void)
{
    fake_crc_power_on_reset();
    fake_crc.require_lock = true;
    /* One window per LAUNCHCORE_CRC32_STM32_CHUNK bytes; interrupts unmasked after. */
    (void)launchcore_crc32(buffer, 2u * LAUNCHCORE_CRC32_STM32_CHUNK + 1u);
    assert(fake_crc.locks == 3u);
    assert(!fake_crc.primask);
    /* A caller that already masked interrupts keeps them masked. */
    fake_crc.primask = true;
    (void)launchcore_crc32(buffer, 10u);
    assert(fake_crc.primask);
    fake_crc.primask = false;
    assert_clean();
}

static void test_self_test_fallback(void)
{
    fake_crc_power_on_reset();
    fake_crc.require_lock = true;
    fake_crc.fault_xor = 0x00000100u; /* a broken unit */
    assert(!launchcore_crc32_self_test());
    assert(!launchcore_crc32_hardware_active());
    uint32_t writes = fake_crc.writes8 + fake_crc.writes32;
    for (unsigned iter = 0; iter < 200u; ++iter) {
        size_t offset = rng() % 4u;
        size_t len = rng() % 3000u;
        assert(launchcore_crc32(buffer + offset, len) == ref_crc(0u, buffer + offset, len));
    }
    assert(fake_crc.writes8 + fake_crc.writes32 == writes); /* software only */
    fake_crc.fault_xor = 0u;
    assert(launchcore_crc32_self_test());
    assert(launchcore_crc32_hardware_active());
    assert(launchcore_crc32(buffer, 1000u) == ref_crc(0u, buffer, 1000u));
    assert(fake_crc.writes8 + fake_crc.writes32 > writes);
    assert_clean();
}

int main(void)
{
    table_init();
    test_model_check_values();
    fake_crc_power_on_reset();
    fake_crc.require_lock = true;
    test_known_answers(); /* first use runs the self-test */
    test_random_alignments();
    test_streaming();
    test_foreign_state_restored();
    test_lock();
    test_self_test_fallback();
    puts("crc32_stm32: ok");
    return 0;
}
