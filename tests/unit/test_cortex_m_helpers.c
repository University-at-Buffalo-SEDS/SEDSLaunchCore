/* DWT millisecond tick arithmetic, application vector checks and the
 * host no-op build of the Cortex-M7 teardown. */
#include "launchcore/drivers/app_vector.h"
#include "launchcore/drivers/cortex_m7_cache.h"
#include "launchcore/drivers/cortex_m_dwt.h"

#include <assert.h>
#include <stdio.h>

static void test_dwt_tick(void)
{
    launchcore_dwt_tick_t t = {0u, 0u, 0u};
    assert(launchcore_dwt_tick_update(&t, 520000u, 520000000u) == 1u);
    assert(launchcore_dwt_tick_update(&t, 520000u * 10u, 520000000u) == 10u);
    /* 32-bit counter wrap keeps accumulating. */
    t = (launchcore_dwt_tick_t){0u, 0u, 0u};
    t.last = 0xFFFFF000u;
    assert(launchcore_dwt_tick_update(&t, 0x00001000u, 1000000u) == 8u); /* 0x2000 cycles @1 MHz */
    /* Long uptimes beyond one wrap (8.26 s at 520 MHz). */
    t = (launchcore_dwt_tick_t){0u, 0u, 0u};
    uint32_t now = 0u;
    for (unsigned i = 0; i < 5u; ++i) {
        now += 0xF0000000u;
        (void)launchcore_dwt_tick_update(&t, now, 520000000u);
    }
    assert(launchcore_dwt_tick_update(&t, now, 520000000u) ==
           (uint32_t)((5ull * 0xF0000000ull) / 520000u));
    /* Unknown clock: 64 MHz HSI assumed. */
    t = (launchcore_dwt_tick_t){0u, 0u, 0u};
    assert(launchcore_dwt_tick_update(&t, 64000u * 3u, 0u) == 3u);
    /* Remainders carry: 4 MHz MSI (a U5 bootloader), 1500 cycles a poll. */
    t = (launchcore_dwt_tick_t){0u, 0u, 0u};
    uint32_t cycles = 0u, ms = 0u;
    for (unsigned i = 0; i < 1000u; ++i) ms = launchcore_dwt_tick_update(&t, cycles += 1500u, 4000000u);
    assert(ms == 375u);
    /* Polls far faster than a millisecond never advance it early. */
    t = (launchcore_dwt_tick_t){0u, 0u, 0u};
    cycles = 0u;
    for (unsigned i = 0; i < 1000u; ++i) ms = launchcore_dwt_tick_update(&t, cycles += 25u, 160000000u);
    assert(ms == 0u);
    launchcore_dwt_init();
    assert(launchcore_dwt_millis(520000000u) == 0u);
    launchcore_dwt_delay_ms(5u, 520000000u); /* no-op on the host */
}

static void test_app_vector(void)
{
    const launchcore_app_slot_t slots[] = {
        {0x90040400u, 0x90040000u, 0x01000000u},
        {0x91040400u, 0x91040000u, 0x01000000u},
    };
    const launchcore_region_t stack[] = {
        {0x20000000u, 0x00020000u},
        {0x24000000u, 0x00050000u},
    };
#define OK(v, sp, r) launchcore_app_vector_ok(slots, 2u, stack, 2u, (v), (sp), (r))
    assert(OK(0x90040400u, 0x24050000u, 0x90040599u));
    assert(OK(0x91040400u, 0x20020000u, 0x91040401u));
    assert(OK(0x90040400u, 0x24000008u, 0x9103FFFFu)); /* last halfword of slot A */
    assert(!OK(0x90040400u, 0x24000008u, 0x91040041u)); /* reset in slot B */
    assert(!OK(0x90040000u, 0x24050000u, 0x90040599u)); /* not the linked vector table */
    assert(!OK(0x90040600u, 0x24050000u, 0x90040799u));
    assert(!OK(0x90040400u, 0x24050004u, 0x90040599u)); /* SP not 8-byte aligned */
    assert(!OK(0x90040400u, 0x24050008u, 0x90040599u)); /* SP-1 past AXI SRAM */
    assert(!OK(0x90040400u, 0x24000000u, 0x90040599u)); /* SP-1 below AXI SRAM, above DTCM */
    assert(!OK(0x90040400u, 0x00000000u, 0x90040599u));
    assert(!OK(0x90040400u, 0x24050000u, 0x90040598u)); /* not Thumb */
    assert(!OK(0x90040400u, 0x24050000u, 0x900403F1u)); /* before the vector table */
    const launchcore_app_slot_t odd[] = {{0x90000000u, 0x90040000u, 0x1000u}};
    assert(!launchcore_app_vector_ok(odd, 1u, stack, 2u, 0x90000000u, 0x24050000u, 0x90000101u));
#undef OK
}

int main(void)
{
    test_dwt_tick();
    test_app_vector();
    launchcore_cortex_m7_prepare_jump();
    puts("cortex-m helpers ok");
    return 0;
}
