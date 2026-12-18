#pragma once

/*
 * Thermal protection (docs/thermal.md).
 *
 * Two parts:
 *
 * 1. The governor (bootloader/src/thermal.c, in the core library, so an
 *    application can use it too): pure policy. Given the chip temperature in
 *    tenths of a degree C, it picks a speed step, 0 = full speed up to
 *    steps - 1 = slowest, and says when the temperature is critical. It never
 *    touches hardware.
 *
 * 2. The bootloader hook (bootloader/src/thermal_boot.c, LAUNCHCORE_THERMAL=1):
 *    reads the board's sensor, applies the steps through the board, pauses the
 *    CPU on the slowest steps, powers down at the critical temperature where
 *    LAUNCHCORE_THERMAL_POWER_DOWN and the board allow it, and
 *    reports the result to the application in boot-info (version 1.1).
 *
 * Step model of the bootloader hook: the board has LAUNCHCORE_THERMAL_CLOCK_STEPS
 * clock steps (0 = full speed). The hook adds three pause steps after them, in
 * which the CPU also sleeps 1/4, 2/4 and 3/4 of the time. The H7 Prototype: 520 MHz,
 * 260 MHz (bus clocks unchanged), then 260 MHz with pauses: five steps.
 *
 * Only integer arithmetic: bootloaders without an FPU can use it.
 */

#include "launchcore/config.h"
#include <stdbool.h>
#include <stdint.h>

/* A temperature the sensor could not give. */
#define LAUNCHCORE_THERMAL_UNREADABLE INT16_MIN

/* Defaults (STM32H735, Tj max 125 C): slow down from 90 C, hold at or below
 * the 100 C limit, speed up again at or below 85 C, power down at 115 C, and
 * after a thermal power-down go back down while still at or above 105 C. A
 * board overrides any of them in its LaunchCore config file. */
#ifndef LAUNCHCORE_THERMAL_HOT_DC
#define LAUNCHCORE_THERMAL_HOT_DC 900
#endif
#ifndef LAUNCHCORE_THERMAL_LIMIT_DC
#define LAUNCHCORE_THERMAL_LIMIT_DC 1000
#endif
#ifndef LAUNCHCORE_THERMAL_COOL_DC
#define LAUNCHCORE_THERMAL_COOL_DC 850
#endif
#ifndef LAUNCHCORE_THERMAL_CRITICAL_DC
#define LAUNCHCORE_THERMAL_CRITICAL_DC 1150
#endif
#ifndef LAUNCHCORE_THERMAL_RESTART_DC
#define LAUNCHCORE_THERMAL_RESTART_DC 1050
#endif
/* One step slower at most this often while hot; at the limit, every reading. */
#ifndef LAUNCHCORE_THERMAL_DOWN_HOLD_MS
#define LAUNCHCORE_THERMAL_DOWN_HOLD_MS 1000u
#endif
/* One step faster at most this often while cool. */
#ifndef LAUNCHCORE_THERMAL_UP_HOLD_MS
#define LAUNCHCORE_THERMAL_UP_HOLD_MS 3000u
#endif
/* This many unreadable readings in a row count as hot. */
#ifndef LAUNCHCORE_THERMAL_BAD_READS_MAX
#define LAUNCHCORE_THERMAL_BAD_READS_MAX 4u
#endif
/* The bootloader reads the sensor this often. */
#ifndef LAUNCHCORE_THERMAL_PERIOD_MS
#define LAUNCHCORE_THERMAL_PERIOD_MS 250u
#endif
/* Clock steps the board has (1 = it cannot slow its clock, pauses only). */
#ifndef LAUNCHCORE_THERMAL_CLOCK_STEPS
#define LAUNCHCORE_THERMAL_CLOCK_STEPS 2u
#endif
#define LAUNCHCORE_THERMAL_PAUSE_STEPS 3u
#define LAUNCHCORE_THERMAL_STEPS (LAUNCHCORE_THERMAL_CLOCK_STEPS + LAUNCHCORE_THERMAL_PAUSE_STEPS)
/* Longest single pause, so a slow caller never sleeps for long at once. */
#define LAUNCHCORE_THERMAL_PAUSE_MAX_MS 200u
/* No pauses this long after the last byte on the recovery link
 * (launchcore_thermal_boot_link_active()): a pause would drop bytes on a
 * polled UART. */
#ifndef LAUNCHCORE_THERMAL_LINK_HOLD_MS
#define LAUNCHCORE_THERMAL_LINK_HOLD_MS 2000u
#endif

/* ---- governor */

typedef struct {
    int16_t hot_dc;          /* slow down at or above */
    int16_t limit_dc;        /* slow down at every reading at or above */
    int16_t cool_dc;         /* speed up at or below */
    int16_t critical_dc;     /* straight to the slowest step, critical */
    uint32_t down_hold_ms;
    uint32_t up_hold_ms;
    uint8_t bad_reads_max;
    uint8_t steps;           /* 1..255; slowest step = steps - 1 */
} launchcore_thermal_policy_t;

#define LAUNCHCORE_THERMAL_POLICY_DEFAULT                                                  \
    {                                                                                      \
        .hot_dc = LAUNCHCORE_THERMAL_HOT_DC, .limit_dc = LAUNCHCORE_THERMAL_LIMIT_DC,      \
        .cool_dc = LAUNCHCORE_THERMAL_COOL_DC, .critical_dc = LAUNCHCORE_THERMAL_CRITICAL_DC, \
        .down_hold_ms = LAUNCHCORE_THERMAL_DOWN_HOLD_MS,                                   \
        .up_hold_ms = LAUNCHCORE_THERMAL_UP_HOLD_MS,                                       \
        .bad_reads_max = LAUNCHCORE_THERMAL_BAD_READS_MAX, .steps = LAUNCHCORE_THERMAL_STEPS \
    }

typedef struct {
    uint8_t step;            /* current step */
    bool critical;           /* the last reading was at or above critical_dc */
    bool started;            /* a reading was taken; the first one needs no hold */
    uint8_t bad_reads;       /* unreadable readings in a row */
    int16_t last_dc;         /* last reading, LAUNCHCORE_THERMAL_UNREADABLE if none */
    int16_t max_dc;          /* hottest reading, LAUNCHCORE_THERMAL_UNREADABLE if none */
    uint32_t last_change_ms; /* when the step last changed */
} launchcore_thermal_t;

/* Start at `step` (e.g. the step the bootloader handed over), no readings. */
void launchcore_thermal_init(launchcore_thermal_t *t, uint8_t step);

/* One reading (tenths of a degree C, or LAUNCHCORE_THERMAL_UNREADABLE) at
 * now_ms. Returns the new step:
 *   >= critical_dc   critical, straight to the slowest step
 *   >= limit_dc      one step slower at every reading
 *   >= hot_dc        one step slower, at most once per down_hold_ms
 *   <= cool_dc       one step faster, at most once per up_hold_ms
 *   unreadable       bad_reads_max in a row count as hot
 * The first reading needs no hold. */
uint8_t launchcore_thermal_decide(launchcore_thermal_t *t, const launchcore_thermal_policy_t *p,
    int16_t temp_dc, uint32_t now_ms);

/* Pause share of a step under the bootloader's step model: 0 on the clock
 * steps, then 1, 2 and 3 quarters. */
uint8_t launchcore_thermal_pause_quarters(uint8_t step, uint8_t clock_steps);

/* ---- bootloader hook (LAUNCHCORE_THERMAL=1, bootloader/src/thermal_boot.c) */

/* boot-info thermal_flags */
#define LAUNCHCORE_THERMAL_FLAG_ACTIVE (1u << 0)         /* the bootloader ran thermal protection */
#define LAUNCHCORE_THERMAL_FLAG_SLOWED (1u << 1)         /* it slowed down at some point */
#define LAUNCHCORE_THERMAL_FLAG_AFTER_SHUTDOWN (1u << 2) /* this start follows a thermal power-down */
#define LAUNCHCORE_THERMAL_FLAG_UNREADABLE (1u << 3)     /* the last reading failed */
#define LAUNCHCORE_THERMAL_FLAG_HOT (1u << 4)            /* the last reading was at or above hot_dc */

typedef struct {
    int16_t temp_dc;     /* last reading */
    int16_t max_dc;      /* hottest reading in the bootloader */
    uint8_t step;        /* step when the bootloader finished */
    uint8_t flags;       /* LAUNCHCORE_THERMAL_FLAG_* */
    uint8_t steps;       /* LAUNCHCORE_THERMAL_STEPS */
} launchcore_thermal_boot_status_t;

/* main.c, before the clocks are raised: after a thermal power-down (the
 * board's marker), power down again while the chip is still at or above
 * LAUNCHCORE_THERMAL_RESTART_DC, where power-down is allowed. Otherwise clear the marker and note it for
 * boot-info. */
void launchcore_thermal_boot_check(void);
/* main.c, after platform_clock_init(): first reading, and the governor runs
 * from here on. When critical: slowest step, and power-down where allowed. */
void launchcore_thermal_boot_start(void);
/* Call often during long work (the template calls it from
 * platform_feed_watchdog()): reads every LAUNCHCORE_THERMAL_PERIOD_MS,
 * applies the step, pauses on the pause steps; when critical, slowest step
 * and power-down where allowed.
 * Does nothing before launchcore_thermal_boot_start() and when re-entered. */
void launchcore_thermal_boot_poll(void);
/* The recovery transport (LCRP) calls this for every byte it receives and
 * after every response it sends. For LAUNCHCORE_THERMAL_LINK_HOLD_MS after it,
 * launchcore_thermal_boot_poll() does not pause, so a polled UART without a
 * FIFO loses no bytes. Readings, clock steps and the critical power-down go on
 * as usual. The work done meanwhile is not paid back with a long pause
 * afterwards. */
void launchcore_thermal_boot_link_active(void);
/* A whole frame has arrived and the host now waits for the answer: pauses may
 * run again (e.g. through a long erase) until the next link_active. */
void launchcore_thermal_boot_link_quiet(void);
/* Before the jump: full speed again (the application runs its own clock
 * setup and governor), and the status for boot-info. */
void launchcore_thermal_boot_finish(void);
void launchcore_thermal_boot_status(launchcore_thermal_boot_status_t *out);

/* Board hooks for the bootloader hook. */
/* Chip temperature in tenths of a degree C, LAUNCHCORE_THERMAL_UNREADABLE if
 * the sensor gives none. Called before and after platform_clock_init(). */
int16_t platform_thermal_read_dc(void);
/* Clock step 0 .. LAUNCHCORE_THERMAL_CLOCK_STEPS - 1. Must keep every timing
 * the bootloader relies on right (e.g. update SystemCoreClock). */
void platform_thermal_set_clock_step(uint8_t clock_step);
/* Sleep the CPU about `ms` milliseconds (also feeding the watchdog). */
void platform_thermal_pause_ms(uint32_t ms);
/* Milliseconds since start. */
uint32_t platform_thermal_millis(void);
/* Record a thermal power-down and power down. Must make sure the board starts
 * again by itself later (e.g. a watchdog that runs in Standby) so it can
 * check the temperature again. Does not return. Only called with
 * LAUNCHCORE_THERMAL_POWER_DOWN=1 and platform_thermal_may_power_down(). */
void platform_thermal_power_down(void);
/* Weak, default true: may the board power down now? A flight computer returns
 * false in flight; the bootloader then stays at the slowest step and carries
 * on. Asked at every critical reading and in launchcore_thermal_boot_check(). */
bool platform_thermal_may_power_down(void);
/* Read and clear the board's "the last power-down was thermal" marker. */
bool platform_thermal_take_shutdown_marker(void);
