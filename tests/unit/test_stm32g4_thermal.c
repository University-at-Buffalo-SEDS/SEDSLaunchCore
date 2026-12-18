/* STM32G4 thermal pieces: the ADC temperature conversion, and the bootloader
 * hook as the SEDS G4 boards configure it (no clock step, only the three pause
 * steps; 90/100/85/115 C, restart at 105 C). Built with LAUNCHCORE_THERMAL=1,
 * LAUNCHCORE_THERMAL_CLOCK_STEPS=1 and LAUNCHCORE_THERMAL_POWER_DOWN=1. */
#include "launchcore/drivers/stm32g4_thermal.h"
#include "launchcore/thermal.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* A typical part: TS_CAL1 1034 (30 C), TS_CAL2 1380 (130 C), VREFINT_CAL 1655,
 * all at VDDA = 3.0 V. */
#define CAL1 1034u
#define CAL2 1380u
#define VCAL 1655u

static void test_conversion_at_the_calibration_points(void)
{
    assert(launchcore_stm32g4_ts_to_dc(CAL1, VCAL, CAL1, CAL2, VCAL) == 300);
    assert(launchcore_stm32g4_ts_to_dc(CAL2, VCAL, CAL1, CAL2, VCAL) == 1300);
    assert(launchcore_stm32g4_ts_to_dc(1207u, VCAL, CAL1, CAL2, VCAL) == 800);
}

static void test_conversion_follows_the_real_vdda(void)
{
    /* VDDA = 3.3 V: every reading is 3.0/3.3 of what it is at 3.0 V. Without
     * VREFINT 1160 would read as 66 C instead of 100 C. */
    const uint32_t vref = 1505u;
    assert(launchcore_stm32g4_ts_to_dc(924u, vref, CAL1, CAL2, VCAL) == 248);
    assert(launchcore_stm32g4_ts_to_dc(1129u, vref, CAL1, CAL2, VCAL) == 900);
    assert(launchcore_stm32g4_ts_to_dc(1160u, vref, CAL1, CAL2, VCAL) == 998);
    assert(launchcore_stm32g4_ts_to_dc(1207u, vref, CAL1, CAL2, VCAL) == 1148);
    /* Below the first calibration point too. */
    assert(launchcore_stm32g4_ts_to_dc(1000u, VCAL, CAL1, CAL2, VCAL) == 202);
}

static void test_conversion_rejects_nonsense(void)
{
    /* Erased or crossed calibration. */
    assert(launchcore_stm32g4_ts_to_dc(1100u, VCAL, 0xFFFFu, 0xFFFFu, 0xFFFFu) == INT16_MIN);
    assert(launchcore_stm32g4_ts_to_dc(1100u, VCAL, CAL2, CAL1, VCAL) == INT16_MIN);
    assert(launchcore_stm32g4_ts_to_dc(1100u, VCAL, CAL1, CAL1, VCAL) == INT16_MIN);
    assert(launchcore_stm32g4_ts_to_dc(1100u, VCAL, CAL1, CAL2, 0u) == INT16_MIN);
    /* VREFINT reading of 0, or under half the calibration value (VDDA > 6 V). */
    assert(launchcore_stm32g4_ts_to_dc(1100u, 0u, CAL1, CAL2, VCAL) == INT16_MIN);
    assert(launchcore_stm32g4_ts_to_dc(1100u, VCAL / 2u - 1u, CAL1, CAL2, VCAL) == INT16_MIN);
    /* More than 12 bits. */
    assert(launchcore_stm32g4_ts_to_dc(4096u, VCAL, CAL1, CAL2, VCAL) == INT16_MIN);
    assert(launchcore_stm32g4_ts_to_dc(1100u, 4096u, CAL1, CAL2, VCAL) == INT16_MIN);
    /* Not a chip temperature: a reading of 0, or full scale. */
    assert(launchcore_stm32g4_ts_to_dc(0u, VCAL, CAL1, CAL2, VCAL) == INT16_MIN);
    assert(launchcore_stm32g4_ts_to_dc(4095u, VCAL, CAL1, CAL2, VCAL) == INT16_MIN);
}

static void test_largest_inputs_stay_in_32_bits(void)
{
    /* 4095 * 4095 * 16 before the division: no wrap. */
    assert(launchcore_stm32g4_ts_to_dc(4095u, 4095u, 4000u, 4095u, 4095u) == 1300);
    /* The largest quotient (VREFINT at half its calibration value), out of range. */
    assert(launchcore_stm32g4_ts_to_dc(4095u, 2048u, 4000u, 4095u, 4095u) == INT16_MIN);
}

/* ------------------------------------------------------------ bootloader hook */

static struct {
    uint32_t now;
    int16_t temp;
    bool marker;
    unsigned clock_changes;
    unsigned power_downs;
    uint32_t paused_ms;
    unsigned pauses;
    bool deny_power_down;
} fake;

bool platform_thermal_may_power_down(void) { return !fake.deny_power_down; }
int16_t platform_thermal_read_dc(void) { return fake.temp; }
void platform_thermal_set_clock_step(uint8_t s) { (void)s; fake.clock_changes++; }
void platform_thermal_pause_ms(uint32_t ms) { fake.paused_ms += ms; fake.pauses++; fake.now += ms; }
uint32_t platform_thermal_millis(void) { return fake.now; }
void platform_thermal_power_down(void) { fake.power_downs++; }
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

static void run(unsigned polls, uint32_t ms_each)
{
    for (unsigned i = 0u; i < polls; ++i) {
        fake.now += ms_each;
        launchcore_thermal_boot_poll();
    }
}

static void test_g4_policy(void)
{
    const launchcore_thermal_policy_t p = LAUNCHCORE_THERMAL_POLICY_DEFAULT;
    assert(p.hot_dc == 900 && p.limit_dc == 1000 && p.cool_dc == 850 && p.critical_dc == 1150);
    assert(LAUNCHCORE_THERMAL_RESTART_DC == 1050);
    assert(LAUNCHCORE_THERMAL_CLOCK_STEPS == 1u && p.steps == 4u);
    for (uint8_t s = 0u; s < 4u; ++s) assert(launchcore_thermal_pause_quarters(s, 1u) == s);
}

static void test_hot_g4_pauses_without_touching_the_clock(void)
{
    reset_fake(950);
    launchcore_thermal_boot_start();
    run(200u, 50u); /* 10 s at 95 C: down to the slowest pause step */
    launchcore_thermal_boot_status_t st;
    launchcore_thermal_boot_status(&st);
    assert(st.step == 3u && fake.pauses > 0u);
    const uint32_t paused = fake.paused_ms, start = fake.now;
    run(100u, 10u);
    const uint32_t slept = fake.paused_ms - paused, total = fake.now - start;
    assert(slept * 100u / total >= 70u && slept * 100u / total <= 80u);
    fake.temp = 800;
    run(400u, 50u);
    launchcore_thermal_boot_status(&st);
    assert(st.step == 0u);
    launchcore_thermal_boot_finish();
    assert(fake.clock_changes == 0u); /* one clock step: never changed */
}

static void test_critical_g4_powers_down_and_rechecks(void)
{
    reset_fake(700);
    launchcore_thermal_boot_start();
    fake.temp = 1150;
    run(1u, 300u);
    assert(fake.power_downs == 1u);
    launchcore_thermal_boot_finish();

    /* Wake-up from Standby, still 105 C: straight back down. */
    reset_fake(1050);
    fake.marker = true;
    launchcore_thermal_boot_check();
    assert(fake.power_downs == 1u);
    /* 104.9 C: boot on, slowed by the governor. */
    reset_fake(1049);
    fake.marker = true;
    launchcore_thermal_boot_check();
    assert(fake.power_downs == 0u);
    launchcore_thermal_boot_start();
    launchcore_thermal_boot_status_t st;
    launchcore_thermal_boot_status(&st);
    assert((st.flags & LAUNCHCORE_THERMAL_FLAG_AFTER_SHUTDOWN) && st.step == 1u);
    launchcore_thermal_boot_finish();
}

static void test_declined_g4_keeps_running_slowest(void)
{
    reset_fake(1200);
    fake.deny_power_down = true;
    launchcore_thermal_boot_start();
    run(20u, 300u);
    assert(fake.power_downs == 0u && fake.pauses > 0u);
    launchcore_thermal_boot_status_t st;
    launchcore_thermal_boot_status(&st);
    assert(st.step == 3u);
    launchcore_thermal_boot_finish();
}

int main(void)
{
    test_conversion_at_the_calibration_points();
    test_conversion_follows_the_real_vdda();
    test_conversion_rejects_nonsense();
    test_largest_inputs_stay_in_32_bits();
    test_g4_policy();
    test_hot_g4_pauses_without_touching_the_clock();
    test_critical_g4_powers_down_and_rechecks();
    test_declined_g4_keeps_running_slowest();
    puts("stm32g4_thermal: ok");
    return 0;
}
