/* Thermal governor, bootloader hook (against a fake board) and the STM32H7
 * conversions. Built with LAUNCHCORE_THERMAL=1. */
#include "launchcore/drivers/stm32h7_thermal.h"
#include "launchcore/thermal.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const launchcore_thermal_policy_t P = LAUNCHCORE_THERMAL_POLICY_DEFAULT;
#define U LAUNCHCORE_THERMAL_UNREADABLE

/* ------------------------------------------------------------ governor */

static void test_defaults_are_the_h7_limits(void)
{
    assert(P.hot_dc == 900 && P.limit_dc == 1000 && P.cool_dc == 850 && P.critical_dc == 1150);
    assert(LAUNCHCORE_THERMAL_RESTART_DC == 1050);
    assert(P.cool_dc < P.hot_dc && P.hot_dc < P.limit_dc && P.limit_dc < LAUNCHCORE_THERMAL_RESTART_DC &&
        LAUNCHCORE_THERMAL_RESTART_DC < P.critical_dc);
    assert(P.steps == 5u && P.down_hold_ms == 1000u && P.up_hold_ms == 3000u && P.bad_reads_max == 4u);
}

static void test_hot_slows_once_a_second(void)
{
    launchcore_thermal_t t;
    launchcore_thermal_init(&t, 0u);
    assert(launchcore_thermal_decide(&t, &P, 950, 0u) == 1u); /* first reading: no hold */
    assert(launchcore_thermal_decide(&t, &P, 950, 250u) == 1u);
    assert(launchcore_thermal_decide(&t, &P, 950, 999u) == 1u);
    assert(launchcore_thermal_decide(&t, &P, 950, 1000u) == 2u);
    assert(launchcore_thermal_decide(&t, &P, 950, 2000u) == 3u);
    assert(launchcore_thermal_decide(&t, &P, 950, 3000u) == 4u);
    assert(launchcore_thermal_decide(&t, &P, 950, 4000u) == 4u); /* slowest */
    assert(!t.critical && t.max_dc == 950);
}

static void test_limit_slows_at_every_reading(void)
{
    launchcore_thermal_t t;
    launchcore_thermal_init(&t, 0u);
    for (uint32_t i = 0u; i < 4u; ++i) assert(launchcore_thermal_decide(&t, &P, 1000, i * 250u) == i + 1u);
}

static void test_cool_speeds_up_every_three_seconds_and_between_holds(void)
{
    launchcore_thermal_t t;
    launchcore_thermal_init(&t, 3u);
    assert(launchcore_thermal_decide(&t, &P, 870, 0u) == 3u);  /* between cool and hot: stay */
    assert(launchcore_thermal_decide(&t, &P, 850, 100u) == 3u); /* 3 s from the start first */
    assert(launchcore_thermal_decide(&t, &P, 850, 3000u) == 2u);
    assert(launchcore_thermal_decide(&t, &P, 850, 5999u) == 2u);
    assert(launchcore_thermal_decide(&t, &P, 850, 6000u) == 1u);
    assert(launchcore_thermal_decide(&t, &P, 850, 9000u) == 0u);
    assert(launchcore_thermal_decide(&t, &P, 850, 12000u) == 0u);
}

static void test_critical_goes_straight_to_slowest(void)
{
    launchcore_thermal_t t;
    launchcore_thermal_init(&t, 0u);
    assert(launchcore_thermal_decide(&t, &P, 400, 0u) == 0u);
    assert(launchcore_thermal_decide(&t, &P, 1150, 10u) == 4u && t.critical);
    assert(launchcore_thermal_decide(&t, &P, 1149, 20u) == 4u && !t.critical);
    assert(t.max_dc == 1150 && t.last_dc == 1149);
}

static void test_unreadable_counts_as_hot_after_four(void)
{
    launchcore_thermal_t t;
    launchcore_thermal_init(&t, 0u);
    for (int i = 0; i < 3; ++i) assert(launchcore_thermal_decide(&t, &P, U, (uint32_t)i * 250u) == 0u);
    assert(launchcore_thermal_decide(&t, &P, U, 750u) == 0u); /* hot now, but within the 1 s hold */
    assert(launchcore_thermal_decide(&t, &P, U, 1000u) == 1u);
    assert(t.max_dc == U && t.last_dc == U);
    assert(launchcore_thermal_decide(&t, &P, 500, 1250u) == 1u && t.bad_reads == 0u);
}

static void test_pause_quarters(void)
{
    const uint8_t want[] = {0u, 0u, 1u, 2u, 3u, 3u};
    for (uint8_t s = 0u; s < sizeof(want); ++s) assert(launchcore_thermal_pause_quarters(s, 2u) == want[s]);
    /* A board that cannot slow its clock: full speed, then pauses. */
    assert(launchcore_thermal_pause_quarters(0u, 1u) == 0u);
    assert(launchcore_thermal_pause_quarters(1u, 1u) == 1u);
    assert(launchcore_thermal_pause_quarters(0u, 0u) == 0u);
}

/* ------------------------------------------------------------ STM32H7 maths */

static void test_dts_conversion(void)
{
    /* FMT0 = 2000 * 100 Hz at T0 = 30 C, 1000 Hz per degree; 130 MHz PCLK,
     * 1 sampling period: 520 counts = 250 kHz = 80.0 C. */
    const uint32_t t0valr1 = 2000u, ramp = 1000u;
    assert(launchcore_stm32h7_dts_to_dc(130000000u, 1u, 520u, t0valr1, ramp) == 800);
    assert(launchcore_stm32h7_dts_to_dc(130000000u, 1u, 650u, t0valr1, ramp) == 300); /* 200 kHz = FMT0 */
    /* T0 code 1 = 130 C. */
    assert(launchcore_stm32h7_dts_to_dc(130000000u, 1u, 650u, (1u << 16) | 2000u, ramp) == 1300);
    /* The same reading at the bootloader's early 64 MHz. */
    assert(launchcore_stm32h7_dts_to_dc(64000000u, 1u, 256u, t0valr1, ramp) == 800);
    /* Nonsense gives no temperature. */
    assert(launchcore_stm32h7_dts_to_dc(130000000u, 1u, 0u, t0valr1, ramp) == INT16_MIN);
    assert(launchcore_stm32h7_dts_to_dc(130000000u, 1u, 520u, t0valr1, 0u) == INT16_MIN);
    assert(launchcore_stm32h7_dts_to_dc(130000000u, 1u, 520u, (2u << 16) | 2000u, ramp) == INT16_MIN);
    assert(launchcore_stm32h7_dts_to_dc(130000000u, 0u, 520u, t0valr1, ramp) == INT16_MIN);
    assert(launchcore_stm32h7_dts_to_dc(130000000u, 1u, 1u, t0valr1, ramp) == INT16_MIN);
}

static void test_d1cfgr_steps(void)
{
    /* H7 Prototype: D1CPRE /1, D1PPRE /2, HPRE /2 -> CPU /2, HPRE /1. */
    assert(launchcore_stm32h7_d1cfgr_for_step(0x48u, 0u) == 0x48u);
    assert(launchcore_stm32h7_d1cfgr_for_step(0x48u, 1u) == 0x840u);
    /* HPRE /4 -> /2. */
    assert(launchcore_stm32h7_d1cfgr_for_step(0x49u, 1u) == 0x848u);
    /* No room: HPRE /1, or the CPU already divided. */
    assert(launchcore_stm32h7_d1cfgr_for_step(0x40u, 1u) == 0x40u);
    assert(launchcore_stm32h7_d1cfgr_for_step(0x848u, 1u) == 0x848u);
    /* HPRE /16 -> /8; /64 and above have no code for half: unchanged. */
    assert(launchcore_stm32h7_d1cfgr_for_step(0x4Bu, 1u) == 0x84Au);
    assert(launchcore_stm32h7_d1cfgr_for_step(0x4Cu, 1u) == 0x4Cu);
    assert(launchcore_stm32h7_d1cfgr_for_step(0x4Fu, 1u) == 0x4Fu);
}

/* ------------------------------------------------------------ bootloader hook */

static struct {
    uint32_t now;
    int16_t temp;
    bool marker;
    uint8_t clock_step;
    unsigned clock_changes;
    unsigned power_downs;
    uint8_t clock_at_power_down;
    uint32_t paused_ms;
    unsigned pauses;
    bool deny_power_down; /* a flight computer in flight */
    unsigned power_down_asks;
} fake;

/* Built twice: LAUNCHCORE_THERMAL_POWER_DOWN=1 and =0 (only slows down). */
#define PD (LAUNCHCORE_THERMAL_POWER_DOWN ? 1u : 0u)
bool platform_thermal_may_power_down(void) { fake.power_down_asks++; return !fake.deny_power_down; }

int16_t platform_thermal_read_dc(void) { return fake.temp; }
void platform_thermal_set_clock_step(uint8_t s) { fake.clock_step = s; fake.clock_changes++; }
void platform_thermal_pause_ms(uint32_t ms) { fake.paused_ms += ms; fake.pauses++; fake.now += ms; }
uint32_t platform_thermal_millis(void) { return fake.now; }
void platform_thermal_power_down(void) { fake.power_downs++; fake.clock_at_power_down = fake.clock_step; }
bool platform_thermal_take_shutdown_marker(void)
{
    const bool m = fake.marker;
    fake.marker = false;
    return m;
}

static void reset_fake(int16_t temp)
{
    memset(&fake, 0, sizeof(fake));
    fake.temp = temp;
    fake.now = 5u;
}

static void test_boot_check_after_thermal_power_down(void)
{
    reset_fake(1060);
    fake.marker = true;
    launchcore_thermal_boot_check();
    assert(fake.power_downs == PD); /* still at or above 105 C */

    reset_fake(1040);
    fake.marker = true;
    launchcore_thermal_boot_check();
    assert(fake.power_downs == 0u && !fake.marker);
    launchcore_thermal_boot_start();
    launchcore_thermal_boot_status_t st;
    launchcore_thermal_boot_status(&st);
    assert(st.flags & LAUNCHCORE_THERMAL_FLAG_AFTER_SHUTDOWN);
    assert(st.flags & LAUNCHCORE_THERMAL_FLAG_HOT);
    launchcore_thermal_boot_finish();

    reset_fake(U);
    fake.marker = true;
    launchcore_thermal_boot_check(); /* unreadable: go on, the governor treats it as hot */
    assert(fake.power_downs == 0u);

    reset_fake(1200);
    launchcore_thermal_boot_check(); /* no marker: nothing to check */
    assert(fake.power_downs == 0u);
}

static void test_cool_boot_stays_at_full_speed(void)
{
    reset_fake(450);
    launchcore_thermal_boot_start();
    for (int i = 0; i < 100; ++i) {
        fake.now += 50u;
        launchcore_thermal_boot_poll();
    }
    assert(fake.clock_changes == 0u && fake.pauses == 0u && fake.power_downs == 0u);
    launchcore_thermal_boot_finish();
    launchcore_thermal_boot_status_t st;
    launchcore_thermal_boot_status(&st);
    assert(st.temp_dc == 450 && st.max_dc == 450 && st.step == 0u && st.steps == 5u);
    assert(st.flags == LAUNCHCORE_THERMAL_FLAG_ACTIVE);
}

static void test_hot_boot_slows_pauses_and_recovers(void)
{
    reset_fake(950);
    launchcore_thermal_boot_start();
    assert(fake.clock_step == 1u); /* first reading: one step down at once */
    /* Reads only every 250 ms, however often it is polled. */
    fake.now += 100u;
    launchcore_thermal_boot_poll();
    assert(fake.clock_changes == 1u && fake.pauses == 0u);
    /* Hold the heat for 3 s: steps 2 and 3 pause the CPU. */
    for (int i = 0; i < 60; ++i) {
        fake.now += 50u;
        launchcore_thermal_boot_poll();
    }
    assert(fake.clock_step == 1u && fake.clock_changes == 1u); /* pause steps keep the clock step */
    assert(fake.pauses > 0u && fake.paused_ms > 0u);
    /* Pause share at the slowest step: 3 quarters, so about 3 ms of sleep per ms of work. */
    for (int i = 0; i < 200; ++i) {
        fake.now += 50u;
        launchcore_thermal_boot_poll();
    }
    uint32_t paused = fake.paused_ms, start = fake.now;
    for (int i = 0; i < 100; ++i) {
        fake.now += 10u;
        launchcore_thermal_boot_poll();
    }
    const uint32_t slept = fake.paused_ms - paused, total = fake.now - start;
    assert(slept * 100u / total >= 70u && slept * 100u / total <= 80u);
    /* Cool down: faster every 3 s, back to full speed. */
    fake.temp = 600;
    for (int i = 0; i < 400; ++i) {
        fake.now += 50u;
        launchcore_thermal_boot_poll();
    }
    assert(fake.clock_step == 0u);
    launchcore_thermal_boot_status_t st;
    launchcore_thermal_boot_status(&st);
    assert(st.step == 0u && (st.flags & LAUNCHCORE_THERMAL_FLAG_SLOWED) && st.max_dc == 950);
    launchcore_thermal_boot_finish();
}

static void test_critical_powers_down_at_the_slowest_clock(void)
{
    reset_fake(700);
    launchcore_thermal_boot_start();
    fake.temp = 1160;
    fake.now += 300u;
    launchcore_thermal_boot_poll();
    assert(fake.power_downs == PD && fake.clock_step == 1u && (!PD || fake.clock_at_power_down == 1u));
    launchcore_thermal_boot_finish();

    reset_fake(1150); /* already critical at the first reading */
    launchcore_thermal_boot_start();
    assert(fake.power_downs == PD);
    launchcore_thermal_boot_finish();
}

/* The board declines (flight computer in flight): no power-down, it stays at
 * the slowest step and carries on, the restart check included. */
static void test_declined_power_down_keeps_running_slowest(void)
{
    reset_fake(700);
    fake.deny_power_down = true;
    launchcore_thermal_boot_start();
    fake.temp = 1200;
    for (int i = 0; i < 20; ++i) {
        fake.now += 300u;
        launchcore_thermal_boot_poll();
    }
    assert(fake.power_downs == 0u);
    assert(fake.power_down_asks == (PD ? 20u : 0u));
    launchcore_thermal_boot_status_t st;
    launchcore_thermal_boot_status(&st);
    assert(st.step == LAUNCHCORE_THERMAL_STEPS - 1u && (st.flags & LAUNCHCORE_THERMAL_FLAG_HOT));
    assert(fake.clock_step == 1u && fake.pauses > 0u);
    launchcore_thermal_boot_finish();
    assert(fake.clock_step == 0u);

    reset_fake(1100);
    fake.deny_power_down = true;
    fake.marker = true;
    launchcore_thermal_boot_check();
    assert(fake.power_downs == 0u);
    launchcore_thermal_boot_start();
    launchcore_thermal_boot_status(&st);
    assert(st.flags & LAUNCHCORE_THERMAL_FLAG_AFTER_SHUTDOWN);
    launchcore_thermal_boot_finish();
}

static void test_finish_goes_back_to_full_speed_and_stops_polling(void)
{
    reset_fake(1000);
    launchcore_thermal_boot_start();
    assert(fake.clock_step == 1u);
    launchcore_thermal_boot_finish();
    assert(fake.clock_step == 0u);
    launchcore_thermal_boot_status_t st;
    launchcore_thermal_boot_status(&st);
    assert(st.step == 1u); /* the step it was at, for the application */
    const unsigned changes = fake.clock_changes;
    fake.now += 10000u;
    launchcore_thermal_boot_poll();
    assert(fake.clock_changes == changes && fake.pauses == 0u);
}

static void test_unreadable_sensor_is_reported(void)
{
    reset_fake(U);
    launchcore_thermal_boot_start();
    launchcore_thermal_boot_finish();
    launchcore_thermal_boot_status_t st;
    launchcore_thermal_boot_status(&st);
    assert(st.flags & LAUNCHCORE_THERMAL_FLAG_UNREADABLE);
    assert(st.temp_dc == U && st.max_dc == U);
}

/* Recovery link traffic: no pauses while bytes arrive and for
 * LAUNCHCORE_THERMAL_LINK_HOLD_MS after the last one; readings, clock steps and
 * the critical power-down go on. No catch-up pause afterwards. */
static void test_recovery_link_holds_pauses(void)
{
    reset_fake(1000); /* at the limit: one step slower at every reading */
    launchcore_thermal_boot_start();
    for (int i = 0; i < 300; ++i) { /* readings every 250 ms: 3 s */
        fake.now += 10u;
        launchcore_thermal_boot_poll();
    }
    launchcore_thermal_boot_status_t st;
    launchcore_thermal_boot_status(&st);
    assert(st.step == LAUNCHCORE_THERMAL_STEPS - 1u && fake.pauses > 0u);
    /* A recovery session: a byte every millisecond for 3 s. */
    const unsigned pauses = fake.pauses;
    for (int i = 0; i < 3000; ++i) {
        fake.now += 1u;
        launchcore_thermal_boot_link_active();
        launchcore_thermal_boot_poll();
    }
    assert(fake.pauses == pauses);
    launchcore_thermal_boot_status(&st);
    assert(st.step == LAUNCHCORE_THERMAL_STEPS - 1u && fake.clock_step == 1u);
    /* The link goes quiet: still no pause until the hold has passed. */
    const uint32_t quiet_from = fake.now;
    while (fake.now - quiet_from < LAUNCHCORE_THERMAL_LINK_HOLD_MS - 1u) {
        fake.now += 1u;
        launchcore_thermal_boot_poll();
    }
    assert(fake.pauses == pauses);
    /* Then pauses come back, short ones: the link time is not paid back. */
    const uint32_t before = fake.paused_ms;
    for (int i = 0; i < 20; ++i) {
        fake.now += 1u;
        launchcore_thermal_boot_poll();
    }
    assert(fake.pauses > pauses && fake.paused_ms - before < 100u);
    /* A frame has arrived and is being handled: pauses come back at once. */
    for (int i = 0; i < 100; ++i) {
        fake.now += 1u;
        launchcore_thermal_boot_link_active();
        launchcore_thermal_boot_poll();
    }
    const unsigned held = fake.pauses;
    launchcore_thermal_boot_link_quiet();
    for (int i = 0; i < 20; ++i) {
        fake.now += 1u;
        launchcore_thermal_boot_poll();
    }
    assert(fake.pauses > held);
    /* Critical during a session still powers down (where allowed). */
    fake.temp = 1160;
    for (int i = 0; i < 300; ++i) {
        fake.now += 1u;
        launchcore_thermal_boot_link_active();
        launchcore_thermal_boot_poll();
    }
    assert(fake.power_downs >= PD && (PD || fake.power_downs == 0u));
    launchcore_thermal_boot_finish();
}

int main(void)
{
    test_defaults_are_the_h7_limits();
    test_hot_slows_once_a_second();
    test_limit_slows_at_every_reading();
    test_cool_speeds_up_every_three_seconds_and_between_holds();
    test_critical_goes_straight_to_slowest();
    test_unreadable_counts_as_hot_after_four();
    test_pause_quarters();
    test_dts_conversion();
    test_d1cfgr_steps();
    test_boot_check_after_thermal_power_down();
    test_cool_boot_stays_at_full_speed();
    test_hot_boot_slows_pauses_and_recovers();
    test_critical_powers_down_at_the_slowest_clock();
    test_finish_goes_back_to_full_speed_and_stops_polling();
    test_unreadable_sensor_is_reported();
    test_declined_power_down_keeps_running_slowest();
    test_recovery_link_holds_pauses();
    puts("thermal: ok");
    return 0;
}
