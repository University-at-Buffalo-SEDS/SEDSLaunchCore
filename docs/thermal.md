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
   - **Recovery link:** LCRP calls `launchcore_thermal_boot_link_active()` for
     every byte it receives and after every response it sends. For
     `LAUNCHCORE_THERMAL_LINK_HOLD_MS` (2 s) after that, the poll does not
     pause, so a polled UART without a FIFO loses no bytes of the host's next
     frame.
     - Once a whole frame has arrived, LCRP calls
       `launchcore_thermal_boot_link_quiet()`. Pauses then run again while the
       command is handled (for example through a long erase), because the host
       is only waiting.
     - Readings, clock steps and the critical power-down go on throughout. The
       held-off work is not paid back with a long pause afterwards.
     - Still exposed: a frame that starts after more than 2 s of silence. With
       `tools/launchcore_recover.py --wait-for-bootloader <s>` the tool repeats
       INFO until the bootloader answers, so the session starts fine. Use it
       when the board is hot. Without it, the first request goes out once and
       may be cut by a pause. A later command sent after a long gap may need a
       retry.
     - A board that cannot change its clock (the G4) does not slow down between
       frames of a busy session. Pauses still run while commands are handled,
       and the critical power-down still acts.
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
  200 ms). LCRP traffic holds pauses off (see above). Another recovery
  transport that does not call `launchcore_thermal_boot_link_active()` may need
  a retry while the chip is that hot. The template's millisecond clock adds the time slept, since
  the DWT cycle counter stops in WFI.
- **Power down:** `RTC->BKP30R = 0x54484F54` ("THOT";
  `LAUNCHCORE_STM32H7_THERMAL_BKP` picks another register), IWDG1 started or
  re-armed at about 4 s, then Standby. The watchdog keeps running in Standby
  unless the FZ_IWDG_SDBY option byte stops it (never changed here), so the chip
  starts again about every 4 s, checks the temperature and goes back to Standby
  while it is still hot. An application that powers down for heat should set
  the same marker.

## STM32G4 (`launchcore/drivers/stm32g4_thermal.h`)

No template wiring: a G4 board calls the driver from its own `platform.c`
(`bootloader/drivers/stm32g4/stm32g4_thermal.c`, register code under
`LAUNCHCORE_STM32G4_HW=1`, CMSIS device header `stm32g4xx.h`):

- **Sensor:** ADC1 with the internal temperature sensor (channel 16) and
  VREFINT (channel 18), 12 bits, 640.5-cycle sampling (160 us at the 16 MHz
  reset clock; the datasheet asks for at least 5 us), synchronous clock HCLK/4
  (no ADC12SEL kernel clock needed, at most 42.5 MHz at 170 MHz). Factory
  calibration TS_CAL1 at 30 C (0x1FFF75A8), TS_CAL2 at 130 C (0x1FFF75CA) and
  VREFINT_CAL (0x1FFF75AA), all taken at VDDA = 3.0 V; the VREFINT reading
  scales the sensor reading to the real VDDA, so the board's supply does not
  matter. This driver does not use VREFBUF; it measures VDDA via VREFINT.
  Start-up as RM0440 asks: deep power-down off, regulator then 20 us,
  single-ended calibration, 4 ADC cycles,
  ADEN and ADRDY, 120 us for the sensor; every wait is bounded and a sensor that
  does not answer reads as unreadable (the governor counts 4 in a row as hot).
  `launchcore_stm32g4_adc_stop()`, from `platform_deinit_before_jump()`, resets
  ADC1/ADC2 and their common registers (CCR VSENSESEL, VREFEN, CKMODE) through
  RCC and turns the ADC12 clock off again, so the application's own ADC setup
  starts from reset state.
- **Clock steps:** none, `LAUNCHCORE_THERMAL_CLOCK_STEPS=1`: on the G4 a lower
  HCLK also moves the UART and FDCAN kernel clocks a recovery transport may use,
  so the G4 slows down with the three pause steps only (steps 0 to 3).
- **Pauses:** as on the H7: WFI with interrupts masked, SysTick waking the CPU
  every millisecond, the watchdog fed each time. The DWT cycle counter stops in
  WFI, so a board's millisecond hook adds the time slept.
- **Power down:** `TAMP->BKP23R = 0x54484F54` ("THOT";
  `LAUNCHCORE_STM32G4_THERMAL_BKP` picks another; the SEDS G4 applications own
  BKP24R to BKP31R), written with the PWR and RTC APB clocks on and DBP set and
  seen set; IWDG started or re-armed at about 4 s (LSI / 64, 2000 counts); wake-up
  flags cleared; Standby (`PWR_CR1.LPMS = 011`). The IWDG keeps counting in
  Standby unless the IWDG_STDBY option bit is cleared (never changed here) and
  its reset ends Standby, so the chip starts again about every 4 s and checks
  the temperature. Shutdown is not used: the LSI and with it the IWDG stop
  there. Reading the marker leaves the PWR/RTC clocks and DBP as it found them.
- **Wiring** (`platform.c`; see the SEDS valve board):

  ```c
  int16_t platform_thermal_read_dc(void) { return launchcore_stm32g4_adc_read_dc(); }
  void platform_thermal_set_clock_step(uint8_t s) { (void)s; }
  static uint32_t s_slept_ms;
  void platform_thermal_pause_ms(uint32_t ms) { launchcore_stm32g4_pause_ms(ms, feed_iwdg); s_slept_ms += ms; }
  uint32_t platform_thermal_millis(void) { return launchcore_dwt_millis(SystemCoreClock) + s_slept_ms; }
  void platform_thermal_power_down(void) { launchcore_stm32g4_thermal_power_down(); }
  bool platform_thermal_take_shutdown_marker(void) { return launchcore_stm32g4_take_thermal_marker(); }
  /* platform_feed_watchdog(): feed, then launchcore_thermal_boot_poll().
   * platform_deinit_before_jump(): launchcore_stm32g4_adc_stop(). */
  ```

The default limits are the H735's (Tj max 125 C). A G4 with temperature range
suffix 6 has a maximum junction temperature of 105 C (suffix 3: 130 C), below
the 115 C critical default: such a board should decide its own
`LAUNCHCORE_THERMAL_*_DC` values.

Finer steps (PLL1 fractional steps with lower VOS levels, the buses slowing too
with each board re-tuning its peripherals) can be added later as more clock
steps; the governor and boot-info do not change.
