/* Bootloader thermal protection: see launchcore/thermal.h and docs/thermal.md. */
#include "launchcore/thermal.h"

#if LAUNCHCORE_THERMAL

static const launchcore_thermal_policy_t s_policy = LAUNCHCORE_THERMAL_POLICY_DEFAULT;
static launchcore_thermal_t s_gov;
static bool s_running;
static bool s_busy;
static bool s_slowed;
static bool s_after_shutdown;
static uint8_t s_clock_step;
static uint32_t s_last_read_ms;
static uint32_t s_work_from_ms; /* start of the work since the last pause */
static bool s_link_seen;
static uint32_t s_link_ms;     /* last byte on the recovery link */

/* Weak default: power down whenever critical. A flight computer overrides it
 * and says no while its application's in-flight marker is set. */
__attribute__((weak)) bool platform_thermal_may_power_down(void)
{
    return true;
}

static bool power_down_allowed(void)
{
    return LAUNCHCORE_THERMAL_POWER_DOWN && platform_thermal_may_power_down();
}

static uint8_t clock_step_of(uint8_t step)
{
    return step < LAUNCHCORE_THERMAL_CLOCK_STEPS ? step : (uint8_t)(LAUNCHCORE_THERMAL_CLOCK_STEPS - 1u);
}

static void set_clock_step(uint8_t clock_step)
{
    if (clock_step == s_clock_step) return;
    platform_thermal_set_clock_step(clock_step);
    s_clock_step = clock_step;
}

static void read_and_apply(uint32_t now)
{
    s_last_read_ms = now;
    const uint8_t before = s_gov.step;
    const uint8_t step = launchcore_thermal_decide(&s_gov, &s_policy, platform_thermal_read_dc(), now);
    if (step > 0u) s_slowed = true;
    if (s_gov.critical) {
        /* Slowest first, so the chip heats as little as possible meanwhile. */
        set_clock_step(clock_step_of(step));
        /* Declined (or power-down off): stay at the slowest step and go on. */
        if (power_down_allowed()) platform_thermal_power_down();
        return;
    }
    if (step != before) set_clock_step(clock_step_of(step));
}

void launchcore_thermal_boot_check(void)
{
    s_after_shutdown = false;
    if (!platform_thermal_take_shutdown_marker()) return;
    const int16_t t = platform_thermal_read_dc();
    /* Unreadable: go on; the governor counts it as hot and slows down. */
    if (t != LAUNCHCORE_THERMAL_UNREADABLE && t >= LAUNCHCORE_THERMAL_RESTART_DC &&
        power_down_allowed()) {
        platform_thermal_power_down();
        return;
    }
    s_after_shutdown = true;
}

void launchcore_thermal_boot_start(void)
{
    launchcore_thermal_init(&s_gov, 0u);
    s_clock_step = 0u;
    s_slowed = false;
    s_link_seen = false;
    s_running = true;
    s_busy = true;
    const uint32_t now = platform_thermal_millis();
    s_work_from_ms = now;
    read_and_apply(now);
    s_busy = false;
}

void launchcore_thermal_boot_poll(void)
{
    if (!s_running || s_busy) return;
    s_busy = true;
    uint32_t now = platform_thermal_millis();
    if (now - s_last_read_ms >= LAUNCHCORE_THERMAL_PERIOD_MS) read_and_apply(now);
    /* Pause steps: sleep q quarters of the time, i.e. q/(4-q) of the work done
     * since the last pause, however rarely this is called. */
    const uint32_t q = launchcore_thermal_pause_quarters(s_gov.step, LAUNCHCORE_THERMAL_CLOCK_STEPS);
    const bool link = s_link_seen && now - s_link_ms < LAUNCHCORE_THERMAL_LINK_HOLD_MS;
    if (q == 0u || link) {
        s_work_from_ms = now;
    } else {
        const uint32_t worked = now - s_work_from_ms;
        if (worked >= 4u - q) {
            uint32_t pause = worked * q / (4u - q);
            if (pause > LAUNCHCORE_THERMAL_PAUSE_MAX_MS) pause = LAUNCHCORE_THERMAL_PAUSE_MAX_MS;
            platform_thermal_pause_ms(pause);
            s_work_from_ms = platform_thermal_millis();
        }
    }
    s_busy = false;
}

void launchcore_thermal_boot_link_active(void)
{
    s_link_ms = platform_thermal_millis();
    s_link_seen = true;
}

void launchcore_thermal_boot_link_quiet(void)
{
    s_link_seen = false;
}

void launchcore_thermal_boot_finish(void)
{
    if (!s_running) return;
    s_busy = true;
    set_clock_step(0u);
    s_running = false;
    s_busy = false;
}

void launchcore_thermal_boot_status(launchcore_thermal_boot_status_t *out)
{
    out->temp_dc = s_gov.last_dc;
    out->max_dc = s_gov.max_dc;
    out->step = s_gov.step;
    out->steps = (uint8_t)LAUNCHCORE_THERMAL_STEPS;
    out->flags = LAUNCHCORE_THERMAL_FLAG_ACTIVE;
    if (s_slowed) out->flags |= LAUNCHCORE_THERMAL_FLAG_SLOWED;
    if (s_after_shutdown) out->flags |= LAUNCHCORE_THERMAL_FLAG_AFTER_SHUTDOWN;
    if (!s_gov.started || s_gov.last_dc == LAUNCHCORE_THERMAL_UNREADABLE) {
        out->flags |= LAUNCHCORE_THERMAL_FLAG_UNREADABLE;
    } else if (s_gov.last_dc >= s_policy.hot_dc) {
        out->flags |= LAUNCHCORE_THERMAL_FLAG_HOT;
    }
}

#endif /* LAUNCHCORE_THERMAL */
