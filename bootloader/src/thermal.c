/* Thermal governor: see launchcore/thermal.h and docs/thermal.md. */
#include "launchcore/thermal.h"

void launchcore_thermal_init(launchcore_thermal_t *t, uint8_t step)
{
    t->step = step;
    t->critical = false;
    t->started = false;
    t->bad_reads = 0u;
    t->last_dc = LAUNCHCORE_THERMAL_UNREADABLE;
    t->max_dc = LAUNCHCORE_THERMAL_UNREADABLE;
    t->last_change_ms = 0u;
}

uint8_t launchcore_thermal_decide(launchcore_thermal_t *t, const launchcore_thermal_policy_t *p,
    int16_t temp_dc, uint32_t now_ms)
{
    const uint8_t slowest = p->steps > 0u ? (uint8_t)(p->steps - 1u) : 0u;
    const bool first = !t->started;
    const uint32_t since = first ? UINT32_MAX : now_ms - t->last_change_ms;
    if (t->step > slowest) t->step = slowest;
    t->started = true;
    t->critical = false;
    t->last_dc = temp_dc;
    bool hot = false, limit = false, cool = false;
    if (temp_dc == LAUNCHCORE_THERMAL_UNREADABLE) {
        if (t->bad_reads < p->bad_reads_max) t->bad_reads++;
        hot = t->bad_reads >= p->bad_reads_max;
    } else {
        t->bad_reads = 0u;
        if (t->max_dc == LAUNCHCORE_THERMAL_UNREADABLE || temp_dc > t->max_dc) t->max_dc = temp_dc;
        if (temp_dc >= p->critical_dc) {
            t->critical = true;
            if (t->step != slowest) {
                t->step = slowest;
                t->last_change_ms = now_ms;
            }
            return t->step;
        }
        hot = temp_dc >= p->hot_dc;
        limit = temp_dc >= p->limit_dc;
        cool = temp_dc <= p->cool_dc;
    }
    if (hot && t->step < slowest && (limit || since >= p->down_hold_ms)) {
        t->step++;
        t->last_change_ms = now_ms;
    } else if (cool && t->step > 0u && since >= p->up_hold_ms) {
        t->step--;
        t->last_change_ms = now_ms;
    }
    return t->step;
}

uint8_t launchcore_thermal_pause_quarters(uint8_t step, uint8_t clock_steps)
{
    if (clock_steps == 0u) clock_steps = 1u;
    if (step < clock_steps) return 0u;
    const uint32_t q = (uint32_t)step - clock_steps + 1u;
    return (uint8_t)(q > 3u ? 3u : q);
}
