/*
 * bootloader/src/sha256_stm32_hal.c against tests/fixtures/fake_stm32_hal.
 * Built three times: legacy API (U5/H7), current API (H5), and legacy API with
 * LAUNCHCORE_SHA256_BOARD_LOCK_COMPAT=1 (H7-Prototype hook names).
 */
#include "fake_stm32_hal.h"
#include "launchcore/image.h"
#include "launchcore/sha256_stm32_hal.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

void fake_sw_sha256(const void *data, size_t len, uint8_t out[32]);

static int lock_depth;
static int lock_calls;
static int unlock_calls;

static void on_lock(void)
{
    assert(lock_depth == 0); /* never nested */
    lock_depth++;
    lock_calls++;
}

static void on_unlock(void)
{
    assert(lock_depth == 1); /* only after a matching lock */
    lock_depth--;
    unlock_calls++;
}

#if LAUNCHCORE_SHA256_BOARD_LOCK_COMPAT
void board_sha256_lock(void) { on_lock(); }
void board_sha256_unlock(void) { on_unlock(); }
#else
void launchcore_sha256_lock(void) { on_lock(); }
void launchcore_sha256_unlock(void) { on_unlock(); }
#endif

static const uint8_t zero_digest[32];

static void reset(void)
{
    fake_hash_reset();
    lock_depth = 0;
    lock_calls = 0;
    unlock_calls = 0;
}

static void assert_released(int digests)
{
    assert(lock_depth == 0);
    assert(lock_calls == digests);
    assert(unlock_calls == digests);
    assert(fake_hash.deinit_calls == (uint32_t)digests);
}

static void test_known_vectors(void)
{
    static const uint8_t abc[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
    static const uint8_t empty[32] = {
        0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14, 0x9a, 0xfb, 0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24,
        0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b, 0x93, 0x4c, 0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55};
    uint8_t out[32];
    reset();
    launchcore_sha256("abc", 3u, out);
    assert(memcmp(out, abc, 32u) == 0);
    launchcore_sha256(NULL, 0u, out);
    assert(memcmp(out, empty, 32u) == 0);
    assert_released(2);
    assert(fake_hash.last_timeout == LAUNCHCORE_SHA256_STM32_HAL_TIMEOUT_MS);
}

/* Every length around the 64-byte block boundary, fed in every split, must
 * match the software digest, and the peripheral only sees whole blocks. */
static void test_block_boundaries(void)
{
    uint8_t data[200];
    for (size_t i = 0; i < sizeof(data); ++i) data[i] = (uint8_t)(i * 131u + 7u);
    const size_t lengths[] = {0u, 1u, 3u, 55u, 56u, 63u, 64u, 65u, 119u, 127u, 128u, 129u, 192u, 200u};
    const size_t steps[] = {1u, 3u, 4u, 63u, 64u, 65u, 200u};
    int digests = 0;
    reset();
    for (size_t li = 0; li < sizeof(lengths) / sizeof(lengths[0]); ++li) {
        size_t len = lengths[li];
        uint8_t expected[32];
        fake_sw_sha256(data, len, expected);
        for (size_t si = 0; si < sizeof(steps) / sizeof(steps[0]); ++si) {
            launchcore_sha256_ctx_t ctx;
            uint8_t out[32];
            uint32_t accumulates_before = fake_hash.accumulate_calls;
            launchcore_sha256_init(&ctx);
            assert(lock_depth == 1); /* held from init to final */
            for (size_t off = 0; off < len; off += steps[si]) {
                size_t n = len - off < steps[si] ? len - off : steps[si];
                launchcore_sha256_update(&ctx, data + off, n);
            }
            assert(launchcore_sha256_final(&ctx, out));
            digests++;
            assert(memcmp(out, expected, 32u) == 0);
            assert(fake_hash.accumulate_calls - accumulates_before == len / 64u);
        }
    }
    assert(fake_hash.bad_size_calls == 0u);
    assert(fake_hash.calls_while_idle == 0u);
    assert_released(digests);
}

static void test_init_failure(void)
{
    uint8_t data[130];
    memset(data, 0x5A, sizeof(data));
    uint8_t out[32];
    reset();
    fake_hash.fail_init = true;
    launchcore_sha256_ctx_t ctx;
    launchcore_sha256_init(&ctx);
    assert(lock_depth == 1); /* still held until final, as on success */
    launchcore_sha256_update(&ctx, data, sizeof(data));
    memset(out, 0xA5, sizeof(out));
    assert(!launchcore_sha256_final(&ctx, out));
    assert(memcmp(out, zero_digest, 32u) == 0);
    assert(fake_hash.accumulate_calls == 0u && fake_hash.last_calls == 0u);
    assert_released(1);

    /* The next digest after a failure works normally. */
    fake_hash.fail_init = false;
    uint8_t expected[32];
    fake_sw_sha256(data, sizeof(data), expected);
    assert(launchcore_sha256(data, sizeof(data), out));
    assert(memcmp(out, expected, 32u) == 0);
    assert_released(2);
}

static void test_accumulate_failure(void)
{
    uint8_t data[300];
    memset(data, 0x11, sizeof(data));
    uint8_t out[32];
    for (uint32_t failing = 1u; failing <= 4u; ++failing) {
        reset();
        fake_hash.fail_accumulate_call = failing;
        memset(out, 0xA5, sizeof(out));
        assert(!launchcore_sha256(data, sizeof(data), out));
        assert(memcmp(out, zero_digest, 32u) == 0);
        assert(fake_hash.last_calls == 0u); /* final never reaches the HAL */
        assert_released(1);
    }
}

static void test_final_failure(void)
{
    uint8_t out[32];
    reset();
    fake_hash.fail_last = true;
    assert(!launchcore_sha256("abc", 3u, out));
    assert(memcmp(out, zero_digest, 32u) == 0); /* not the HAL's garbage */
    assert_released(1);
}

static void test_invalid_arguments(void)
{
    uint8_t out[32];
    launchcore_sha256_ctx_t ctx;
    reset();
    launchcore_sha256_init(&ctx);
    launchcore_sha256_update(&ctx, NULL, 5u);
    launchcore_sha256_update(&ctx, "abc", 3u); /* stays failed */
    assert(!launchcore_sha256_final(&ctx, out));
    assert(memcmp(out, zero_digest, 32u) == 0);
    assert_released(1);

    launchcore_sha256_init(&ctx);
    assert(!launchcore_sha256_final(&ctx, NULL)); /* releases without writing */
    assert_released(2);

    /* An update or final after final, without a new init, fails closed and
     * never touches the de-initialised peripheral. */
    launchcore_sha256_update(&ctx, "abc", 3u);
    assert(fake_hash.calls_while_idle == 0u);
}

int main(void)
{
    test_known_vectors();
    test_block_boundaries();
    test_init_failure();
    test_accumulate_failure();
    test_final_failure();
    test_invalid_arguments();
    printf("sha256_stm32_hal (API %d%s) ok\n", FAKE_HAL_NEW_API ? 2 : 1,
           LAUNCHCORE_SHA256_BOARD_LOCK_COMPAT ? ", board lock hooks" : "");
    return 0;
}
