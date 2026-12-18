# Thermal Protection

A chip that runs too hot wears out faster and can run away thermally. LaunchCore
has a small governor that slows the chip down as it heats up and speeds it up
again as it cools, so it runs as fast as it can without overheating, and powers
it down when it gets dangerously hot. The bootloader runs it from the start,
including through a long update install, and hands its state to the application.

Off by default: `LAUNCHCORE_THERMAL=1` turns it on in the bootloader.

## The governor (`launchcore/thermal.h`, `bootloader/src/thermal.c`)

Pure policy, integer only, in the core library, so an application can run the
same one. It gets a temperature in tenths of a degree C (or
`LAUNCHCORE_THERMAL_UNREADABLE`) and the time, and gives a step: 0 = full speed
up to `steps - 1` = slowest.

| Reading | Action |
| --- | --- |
| >= critical (115 C) | straight to the slowest step; `critical` is set |
| >= limit (100 C) | one step slower at every reading |
| >= hot (90 C) | one step slower, at most once per `down_hold_ms` (1 s) |
| <= cool (85 C) | one step faster, at most once per `up_hold_ms` (3 s) |
| unreadable | 4 in a row count as hot |

The first reading needs no hold. Defaults are for the STM32H735 (Tj max 125 C);
a board overrides `LAUNCHCORE_THERMAL_HOT_DC`, `_LIMIT_DC`, `_COOL_DC`,
`_CRITICAL_DC`, `_RESTART_DC`, `_DOWN_HOLD_MS`, `_UP_HOLD_MS`,
`_BAD_READS_MAX`, `_PERIOD_MS` and `_CLOCK_STEPS` in its LaunchCore config file.

## In the bootloader (`bootloader/src/thermal_boot.c`)

`main.c`, with `LAUNCHCORE_THERMAL=1`:

1. Before `platform_clock_init()`: `launchcore_thermal_boot_check()`. If the
   board's marker says the last power-down was thermal and the chip is still at
   or above `LAUNCHCORE_THERMAL_RESTART_DC` (105 C), power down again (only
   where power-down is allowed, see below). Otherwise clear the marker and
   report `AFTER_SHUTDOWN` in boot-info.
2. After it: `launchcore_thermal_boot_start()`, the first reading.
3. Throughout: `launchcore_thermal_boot_poll()` reads every
   `LAUNCHCORE_THERMAL_PERIOD_MS` (250 ms), applies the step and pauses the CPU
   on the pause steps. `main.c` calls it between stages; the
   stm32h7_external_basic template also calls it from `platform_feed_watchdog()`,
   which the storage drivers call through long erase and write work and the
   recovery loop calls while it waits.
4. At the critical temperature: slowest clock, then, where power-down is
   allowed, `platform_thermal_power_down()`. Nothing is deferred and nothing
   waits for the chip to cool: an install cut off this way is resumed after the
   restart, as after a power cut (LaunchCore's updates are power-loss safe).
   Where it is not allowed, the bootloader stays at the slowest step and carries
   on.

### Powering down is the board's choice

`LAUNCHCORE_THERMAL_POWER_DOWN` is 0 by default: the bootloader only slows
down. A board that should power down at the critical temperature sets it to 1.
A board that may power down only sometimes also overrides the weak
`platform_thermal_may_power_down()`, asked at every critical reading and at the
restart check. SEDS boards: the valve and actuator boards power down; the
flight computer powers down only when it is not in flight, so its hook returns
false while its application's in-flight marker (a backup register or no-init
RAM word the application sets at launch and clears after landing) is set. A
flight computer that resets mid-flight at 115 C must keep running.
5. Before the jump: `launchcore_thermal_boot_finish()` goes back to full speed,
   since the application runs its own clock setup and governor. Boot-info 1.1
   carries the last and hottest temperatures, the step and the flags
   (`docs/boot_info.md`).

Step model: `LAUNCHCORE_THERMAL_CLOCK_STEPS` clock steps (the board's; 0 = full
speed), then three pause steps in which the CPU also sleeps 1/4, 2/4 and 3/4 of
the time (`launchcore_thermal_pause_quarters()`), however often the poll runs.

### Board hooks

| Hook | Does |
| --- | --- |
| `platform_thermal_read_dc()` | chip temperature, before and after clock setup |
| `platform_thermal_set_clock_step(n)` | clock step; keeps every timing the bootloader uses right |
| `platform_thermal_pause_ms(ms)` | sleeps the CPU, feeding the watchdog |
| `platform_thermal_millis()` | milliseconds |
| `platform_thermal_power_down()` | records a thermal power-down, powers down, and makes sure the board starts again later by itself; does not return (only with `LAUNCHCORE_THERMAL_POWER_DOWN=1`) |
| `platform_thermal_may_power_down()` | weak, default true: whether powering down is allowed now (flight computer: false in flight) |
| `platform_thermal_take_shutdown_marker()` | reads and clears that record |

Compile `bootloader/src/thermal_boot.c` (the governor is in the core sources).

## STM32H7 (`launchcore/drivers/stm32h7_thermal.h`)

The stm32h7_external_basic template supplies all hooks (weak, so a board can
replace any) from `bootloader/drivers/stm32h7/stm32h7_thermal.c`:

- **Sensor:** the digital temperature sensor (DTS), PCLK4 reference, continuous,
  factory calibration. A clock change waits for a measurement made wholly at the
  new clock. The ADC sensor is not used: its reference belongs to the board.
- **Clock steps:** 0 = the board's setup; 1 = CPU at half speed with the AHB and
  APB clocks unchanged (D1CPRE /1 -> /2 and HPRE /2n -> /n, written in the
  order that only ever lowers the AHB clock in between; HPRE /2 to /16 only; on
  the H7 Prototype, 520 -> 260 MHz with the AHB at 260 MHz). PLL1, VOS, flash
  wait states, PLL2 and the HyperBus clocks are never touched. `SystemCoreClock`
  follows, so the DWT millisecond clock and HAL timeouts stay right.
- **Pauses:** WFI with interrupts masked; SysTick, which the bootloader does not
  use otherwise, wakes the CPU every millisecond without running a handler.
  Interrupts stay masked for a pause (at most `LAUNCHCORE_THERMAL_PAUSE_MAX_MS`,
  200 ms), so an interrupt-driven recovery transport may need a retry while the
  chip is that hot. The template's millisecond clock adds the time slept, since
  the DWT cycle counter stops in WFI.
- **Power down:** `RTC->BKP30R = 0x54484F54` ("THOT";
  `LAUNCHCORE_STM32H7_THERMAL_BKP` picks another register), IWDG1 started or
  re-armed at about 4 s, then Standby. The watchdog keeps running in Standby
  unless the FZ_IWDG_SDBY option byte stops it (never changed here), so the chip
  starts again about every 4 s, checks the temperature and goes back to Standby
  while it is still hot. An application that powers down for heat should set
  the same marker.

Finer steps (PLL1 fractional steps with lower VOS levels, the buses slowing too
with each board re-tuning its peripherals) can be added later as more clock
steps; the governor and boot-info do not change.
