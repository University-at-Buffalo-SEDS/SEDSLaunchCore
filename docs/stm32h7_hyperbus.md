# STM32H7 + HyperBus Support

Optional drivers for an STM32H7 bootloader that runs from internal flash and
boots an application executing in place from an external HyperFlash, with a
HyperRAM next to it. They are upstreamed from the H7 Prototype
(STM32H735IGK6 + Infineon S26HL512T HyperFlash + ISSI IS66WVH64M8 HyperRAM),
whose register sequences and values are kept as the defaults. Nothing here is
compiled unless a board lists the files; other boards and templates are
unaffected.

## Layout

```
bootloader/include/launchcore/drivers/   public headers
bootloader/drivers/hyperbus/             HyperBus logic (portable C, host tested)
bootloader/drivers/stm32h7/              STM32H7 register code + portable H7 glue
bootloader/drivers/cortex_m/             generic Cortex-M / Cortex-M7 helpers
bootloader/drivers/common/               portable sequencing (self-update)
```

Files that touch registers need the CMSIS device header (`stm32h7xx.h` with
e.g. `-DSTM32H735xx`); everything else builds on the host and is covered by
`tests/unit`.

| File | Kind | What it does |
| --- | --- | --- |
| `hyperbus/hyperbus_flash.c` | portable, `HB_FASTCODE` | HyperFlash command set, status/timeout decoding, write-buffer page program, sector erase/suspend/resume, ID probe |
| `hyperbus/hyperbus_ram.c` | portable | HyperRAM CR0 write (both byte orders) + memory test |
| `hyperbus/hyperflash_storage.c` | portable | blocking HyperFlash `launchcore_storage_driver_t` backend |
| `hyperbus/hyperbus_port_none.c` | portable | null port (host template builds) |
| `stm32h7/hyperbus_stm32h7.c` | registers, `HB_FASTCODE` | `hb_port_*` hooks on OCTOSPI1/OCTOSPI2 |
| `stm32h7/stm32h7_flash_storage.c` | portable | internal-flash `launchcore_storage_driver_t` backend |
| `stm32h7/stm32h7_flash_hw.c` | registers | unlock/lock, sector erase, flash-word program, D-cache invalidate |
| `stm32h7/stm32h7_flash_hw_none.c` | portable | null internal-flash ops (host template builds) |
| `common/selfupdate.c` | portable, `LAUNCHCORE_RAMFUNC` | single-bank bootloader rewrite sequencing |
| `stm32h7/stm32h7_selfupdate.c` | registers, `LAUNCHCORE_RAMFUNC` | the H7 flash ops for the rewrite + `launchcore_stm32h7_flash_bootloader_image()` |
| `stm32h7/stm32h7_clock.c` | ST HAL | optional PWR + clock bring-up (H7 values) |
| `cortex_m/dwt_tick.c` | registers (generic) | DWT millisecond tick, optional `HAL_GetTick` override |
| `cortex_m/cortex_m7_cache.c` | registers (generic) | pre-jump D/I-cache clean/invalidate/disable, MPU off |
| headers `app_vector.h`, `region.h`, `hyperbus_boot_facts.h` | header only | XIP vector validation, range checks, hand-off facts |

Approximate code size (arm-none-eabi-gcc 14.3, `-mcpu=cortex-m7 -Os`, text
bytes): hyperbus_flash 1038, hyperbus_ram 452, hyperflash_storage 854
(+512 B page buffer), hyperbus_stm32h7 690, stm32h7_flash_storage 758,
stm32h7_flash_hw 382, selfupdate 422, stm32h7_selfupdate 656, stm32h7_clock
180, dwt_tick 176, cortex_m7_cache 176.

## HyperBus driver

`launchcore/drivers/hyperbus.h` keeps the H7 Prototype API (`hb_flash_*`,
`hb_ram_*`, `g_hb_flash`, `g_hb_ram`) and adds device parameters:

- `hb_flash_params_t` (`HB_FLASH_PARAMS_S26HL512T`): expected ID words
  (0x0034/0x006A/0x001A at word 0x800), latency modes to try (variable, then
  fixed), command byte orders (index 1 first) and accepted read orders, tacc 16
  / trwr 3 clocks, 64 MiB, 256 KiB sectors, 512 B pages, 16 B ECC unit,
  10 ms page / 6 s sector timeouts. `hb_flash_probe(NULL)` uses these.
- `hb_ram_params_t` (`HB_RAM_PARAMS_IS66WVH64M8`): CR0 0x8F1F at register word
  0x800, tacc 6 / trwr 3 fixed latency, byte order index 0 first, 64 MiB.

The probe tries every enabled (latency, command order) pair in the H7 order
and accepts the first whose ID-CFI read decodes, in either byte order, to the
expected ID words; a part with another ID, or a latency that does not match
the device, is rejected. The HyperRAM is configured in each byte order in turn
and accepted only when its memory test passes: address-dependent patterns at
offsets spread over the device (all written before any read back, so aliasing
from a stuck or unconnected address line is caught), then a byte-lane test.
Probe offsets that do not fit a smaller part are skipped.

The OCTOSPI register code talks to the controller through these hooks
(`hb_port_*`), so the protocol logic is tested on the host against a simulated
device (`tests/unit/test_hyperbus.c`). Port defaults, overridable at compile
time: `LAUNCHCORE_HB_FLASH_OSPI` (OCTOSPI1), `LAUNCHCORE_HB_RAM_OSPI`
(OCTOSPI2), `LAUNCHCORE_HB_FLASH_MMAP_BASE` (0x90000000),
`LAUNCHCORE_HB_RAM_MMAP_BASE` (0x70000000). The timeouts use the DWT cycle
counter at `SystemCoreClock`.

### Use from an application executing in place

The same files serve the application. Build them with
`-DHB_FASTCODE='__attribute__((section(".itcm_text"),noinline))'` (as the H7
Prototype's `cmake/h7_application.cmake` does) and place `.itcm_text` in ITCM.
Every `HB_FASTCODE` routine only calls other `HB_FASTCODE` routines, the
`HB_FASTCODE` port hooks or static inlines, reads its parameters from
`g_hb_flash` (RAM), and uses no function pointers, libc or HAL. The
application restores the probe results with `hb_flash_adopt()` from the boot
facts instead of probing again; its ITCM program/erase slices live in the
application (H7 `App/Src/hyperflash_app.c`).

## Storage backends

Both are plain `launchcore_storage_driver_t` objects over absolute addresses,
without routing or lazy erase. The template composes them with the generic
routing driver (`bootloader/src/storage_route.c`, [storage.md](storage.md)):
the internal route refuses a second program of a 32-byte flash word
(`NO_REPROGRAM`), and the HyperFlash route uses lazy erase, so starting an
update or recovery install arms the 16 MiB slot instead of erasing it up front
(about 50 s) and each 256 KiB sector is erased right before its first write.

- `launchcore_hyperflash_storage_driver` (`hyperflash_storage.h`): erase whole
  256 KiB sectors (each polled, watchdog fed around it); write from a 16-byte
  aligned address, split at 512 B page boundaries, the tail padded with 0xFF
  to a whole ECC unit (that unit cannot be programmed again before an erase);
  D-cache invalidated and verified through the memory-mapped window; reads are
  memory mapped. Erase/write are limited to `writable` ranges,
  `is_executable_addr` to `executable` ranges. Accesses before a successful
  probe return `LAUNCHCORE_STORAGE_ERR_INIT`, so a missing HyperFlash does not
  stop the bootloader.
- `launchcore_stm32h7_flash_storage_driver` (`stm32h7_flash.h`): whole 128 KiB
  sectors (erase PSIZE x32 as `FLASH_VOLTAGE_RANGE_3`), 32-byte flash words
  (tail padded with 0xFF), D-cache invalidate, read-back verify. The register
  sequences are those of `HAL_FLASH_Unlock/Lock`, `HAL_FLASHEx_Erase` and
  `HAL_FLASH_Program(FLASHWORD)` on a single-bank part, with the HAL's 50 s
  timeout measured on the DWT counter. Erase/write outside `writable` (which
  excludes the bootloader sector in the template) are refused.

## Bootloader self-update (single bank)

The staging sector and sector 0 share the only flash bank, so the bootloader
cannot program itself while executing from it.
`launchcore_stm32h7_flash_bootloader_image()` (call it from
`platform_flash_bootloader_image()`):

1. From flash: checks the image lies in staging and fits the bootloader
   region, copies it to a RAM buffer padded with 0xFF, checks it is a
   Cortex-M vector table for internal flash (initial SP-1 in AXI SRAM, reset
   handler inside the bootloader region), and re-checks the CRC-32 of the RAM
   copy against the staged source. Any failure returns `false` with the flash
   untouched.
2. Feeds IWDG1, masks interrupts and enters `launchcore_selfupdate_commit()`,
   which runs from RAM (`LAUNCHCORE_RAMFUNC`, section `.RamFunc`) and calls
   only RAM-resident register routines: unlock, wait QW (feeding IWDG1), clear
   flags (CCR1 = 0x1FEF0000); erase sector 0 with x64 parallelism; program
   flash word by flash word (8 stores, DSB, wait QW); clear PG and lock; I-cache
   (and D-cache if enabled) invalidate; compare flash against the RAM copy;
   reset (`NVIC_SystemReset`, inlined).

Once the erase has been issued it never returns to flash code. A failed pass
is retried `attempts` times (1 by default, as on the H7 Prototype) and the
routine resets either way; a failed rewrite needs a debugger. After the reset
the new bootloader finds `BOOTLOADER_UPDATE_PENDING` with a bundle version equal
to its own `LAUNCHCORE_BOOTLOADER_VERSION` and continues with the bundled
application, so no metadata is written from RAM (the update record therefore
shows the continuation, not a separate bootloader `SUCCESS`). If the erase is
refused by write protection the old bootloader comes back and retries the
update on every boot until the bundle is cleared, so drop write protection of
sector 0 before staging a bootloader.

The linker script must put `.RamFunc*` in a RAM output section loaded from
flash (the template's `linker_bootloader.ld` puts it in `.data`). The RAM
routines are compiled with `optimize("no-tree-loop-distribute-patterns")` so
copy loops never become `memcpy` calls into erased flash; check a new port with
`arm-none-eabi-objdump -dr -j .RamFunc <obj>`: there must be no relocations.

The sequencing is host tested with fake flash ops (`tests/unit/test_selfupdate.c`):
operation order, padding, retries, and that no path returns after the erase.
Bundle signatures are checked by the core (Ed25519, `launchcore_enable_signing()`) before the self-update runs.

## Bring-up helpers

- `cortex_m_dwt.h`: `launchcore_dwt_init/millis/delay_ms` for a bootloader
  without SysTick; with `-DLAUNCHCORE_DWT_HAL_HEADER='"stm32h7xx_hal.h"'` the
  file also provides `HAL_GetTick()`/`HAL_InitTick()` like the H7 bootloader.
- `cortex_m7_cache.h`: `launchcore_cortex_m7_prepare_jump()` before handing over
  (CMSIS `SCB_DisableDCache`, `SCB_DisableICache`, `ARM_MPU_Disable` in raw
  registers).
- `stm32h7_clock.h`: `launchcore_stm32h7_clock_init(&cfg)` with
  `LAUNCHCORE_STM32H7_CLOCK_H7_PROTOTYPE` = direct SMPS, VOS0, HSE bypass,
  PLL1 M5 N104 P1 Q4 R2 (520 MHz), HCLK /2, APB1-4 /2, 3 wait states. HAL based;
  keep it equal to the application's `SystemClock_Config()`.
- `app_vector.h`: `launchcore_app_vector_ok()`: the vector table must be a
  slot's linked vector table, SP 8-byte aligned with SP-1 in DTCM or AXI SRAM,
  reset handler Thumb and inside that slot after the vector table.

## Boot facts hook

`hyperbus_boot_facts.h` gathers what the bootloader learned (HyperFlash and
HyperRAM ok flags, reset reason, flash HLCR and byte orders, ID words, RAM
CR0/HLCR). The template calls
`launchcore_board_publish_boot_facts(&facts)` from
`platform_deinit_before_jump()` after both memories are memory mapped again
and before the caches are disabled (the template's weak default does nothing).

The versioned boot-info block ([boot_info.md](boot_info.md)) replaces the H7
Prototype's DTCM mailbox. Build the template with
`LAUNCHCORE_BOOT_INFO_ENABLE=1`, `LAUNCHCORE_BOOT_INFO_PLATFORM_HOOK=1` and
`LAUNCHCORE_BOOT_INFO_ADDR=0x20000000u` (or the linker generator's
`BOOT_INFO_REGION DTCM`) and compile `bootloader/src/boot_info.c`: the
template's `platform_boot_info_fill()` sets `LAUNCHCORE_BOOT_INFO_EXT_RAM_OK` /
`EXT_FLASH_OK` and stores the `launchcore_hyperbus_boot_facts_t` as board data
with tag `0x42483748` ("H7HB"). The application reads it with
`launchcore_boot_info_read()` and `launchcore_boot_info_get_board_data()` and
passes the probed values to `hb_flash_adopt()`.

## The `stm32h7_external_basic` template

Builds on the host with the null port (`build.py bsp-templates`). A firmware
build gets the register drivers when the CMSIS headers are supplied:

```sh
cmake -B build/h7 -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake \
  -DLAUNCHCORE_BOARD=stm32h7_external_basic \
  -DLAUNCHCORE_STM32H7_CMSIS_INCLUDE_DIRS="<Drivers>/CMSIS/Device/ST/STM32H7xx/Include;<Drivers>/CMSIS/Include" \
  -DLAUNCHCORE_STM32H7_DEVICE=STM32H735xx
```

(`board_sources.cmake` in the template adds the sources and sets
`LAUNCHCORE_STM32H7_HW=1`.) Memory map: see `board_config.h` and
`docs/memory_maps.md`.

### What stays board specific

The template provides weak hooks for everything that depends on the board,
not the part:

| Hook | H7 Prototype implementation |
| --- | --- |
| `launchcore_board_clock_init()` | `launchcore_stm32h7_clock_init(&LAUNCHCORE_STM32H7_CLOCK_H7_PROTOTYPE)`; the HSE frequency/bypass, supply wiring (direct SMPS) and PLL values are the board's |
| `launchcore_board_memory_reset_release()` | default drives FLASH_RESET# PF14 and RAM_RESET# PD13 high (no external pull-ups on the H7 Prototype); other boards change the pins or make it empty |
| `launchcore_board_hyperflash_controller_init()` | `MX_OCTOSPI1_Init()`: OCTOSPI kernel clock HCLK3 (260 MHz), prescaler 5 (52 MHz), OCTOSPIM Port1, DEVSIZE 26, CSHT 2, DHQC, delay block, GPIO AF for PC5/PA7/PF11/PB2/PE7/PA2/PH3/PA6/PB0/PE10/PE9/PE11 |
| `launchcore_board_hyperram_controller_init()` | `MX_OCTOSPI2_Init()`: Port2, CSHT 8, CSBOUND 23, REFRESH 200, its pins |
| `launchcore_board_recovery_requested()` / `_deinit()` | USART2 LCRP window of 300 ms (`recovery_transport.c`) |
| `launchcore_board_publish_boot_facts()` | the boot-info writer |
| bundle signature | Ed25519 in the core; the board supplies `keys/*.pub` through `launchcore_enable_signing()` |

The device parameters (`HB_*_PARAMS_*`), the OCTOSPI instance macros and the
`board_config.h` addresses are the other values a different board changes.

## Mapping from H7-Prototype

| H7-Prototype | LaunchCore | H7 can delete |
| --- | --- | --- |
| `Bootloader/hyperbus.h` | `launchcore/drivers/hyperbus.h` (same API; `hb_flash_probe()`/`hb_ram_configure()` take a params pointer, NULL = H7 values) | yes |
| `Bootloader/hyperbus.c` low level (`ospi_*`, mmap, HLCR, DWT) | `drivers/stm32h7/hyperbus_stm32h7.c` | yes |
| `Bootloader/hyperbus.c` HyperFlash commands, probe | `drivers/hyperbus/hyperbus_flash.c` | yes |
| `Bootloader/hyperbus.c` HyperRAM CR0, memtest | `drivers/hyperbus/hyperbus_ram.c` | yes |
| `Bootloader/hyperflash_backend.h`, `hyperflash_boot.c` | `launchcore/drivers/hyperflash_storage.h`, `drivers/hyperbus/hyperflash_storage.c` | yes (the app's `hyperflash_app.c` keeps its own `hf_*`) |
| `Bootloader/storage_board.c` internal_* | `drivers/stm32h7/stm32h7_flash_storage.c` + `stm32h7_flash_hw.c` (register level, no HAL flash) | yes |
| `Bootloader/storage_board.c` external_* | HyperFlash backend; lazy erase moves to the core | yes |
| `Bootloader/storage_board.c` layout/dispatch | template `storage_external_flash.c` (layout, writable/executable ranges, `storage_route` table with lazy HyperFlash erase) | yes |
| `Bootloader/storage_dispatch.c` | core `bootloader/src/storage.c` | yes |
| `platform.c` `HAL_GetTick`/`HAL_InitTick` | `drivers/cortex_m/dwt_tick.c` with `LAUNCHCORE_DWT_HAL_HEADER` | yes |
| `platform.c` `platform_clock_init` | `drivers/stm32h7/stm32h7_clock.c` via `launchcore_board_clock_init()` | yes |
| `platform.c` `memory_reset_lines_init` | template `launchcore_board_memory_reset_release()` default | yes |
| `platform.c` external RAM/flash init | template `platform_external_*_init()` + controller hooks | yes |
| `platform.c` `platform_deinit_before_jump` cache off | `drivers/cortex_m/cortex_m7_cache.c` | yes |
| `platform.c` DTCM mailbox writer, `board_platform.h` mailbox | boot-info block: `bootloader/src/boot_info.c` + the template's `platform_boot_info_fill()`; app side `update_lib/src/boot_info_read.c` | yes |
| `platform.c` `platform_validate_app_vector` | `launchcore/drivers/app_vector.h` | yes |
| `platform.c` `s_new_bootloader`, `ram_rewrite_sector0`, `platform_flash_bootloader_image` | `drivers/common/selfupdate.c` + `drivers/stm32h7/stm32h7_selfupdate.c` | yes |
| `platform.c` reset, watchdog, reset reason | template `platform.c` | yes |
| `platform.c` HMAC signature | replaced by Ed25519 in the core (3.0) | delete |
| `sha256_hardware.c`, `recovery_transport.c` | not part of these drivers | no |
| `board_config.h` | template `board_config.h` (same names and values) | keep as the board's copy |
| `board_platform.h` `board_boot_status_t` | `g_hb_flash`/`g_hb_ram` + boot facts | yes |
| `cmake/linker/bootloader.ld` | template `linker_bootloader.ld` (same sections, `.RamFunc` in `.data`) | keep until linker generation covers `.RamFunc` |
| `Core/Src/octospi.c` (CubeMX) | board hooks above | no (board specific) |
| `cmake/launchcore_h7.cmake` bootloader sources | list `bootloader/drivers/...` files instead of `Bootloader/*.c` | update |
