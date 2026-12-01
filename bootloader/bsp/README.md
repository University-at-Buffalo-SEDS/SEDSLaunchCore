# Built-In BSP Templates

This directory contains basic BSP templates for STM32 families and memory
layouts. They are not concrete board ports. Use them as starting points when
creating a board-specific directory under `bootloader/boards`.

Templates can be built directly during bring-up by passing their directory name
as `LAUNCHCORE_BOARD`:

```sh
python3 build.py build --board stm32g4_internal_basic
python3 build.py build --board stm32h5_internal_basic
python3 build.py build --board stm32h7_external_basic
python3 build.py build --board stm32u7_external_basic
```

All built-in templates can be checked with:

```sh
python3 build.py bsp-templates
```

Templates build signing bootloaders (`LAUNCHCORE_SIGNING=ON`). Host builds
without `-DLAUNCHCORE_SIGNING_PUBLIC_KEYS=...` trust the public RFC 8032 test
key so they link; firmware (toolchain) builds need real `.pub` files or
`-DLAUNCHCORE_SIGNING=OFF` for a no-sign bench bootloader.

Template inventory:

- `templates/stm32g4_internal_basic`
- `templates/stm32g4_external_basic`
- `templates/stm32h5_internal_basic`
- `templates/stm32h5_external_basic`
- `templates/stm32h5_single_slot_external_stage`
- `templates/stm32h7_internal_basic`
- `templates/stm32h7_external_basic`
- `templates/stm32u7_internal_basic`
- `templates/stm32u7_external_basic`

Before using one on hardware, fill in the exact flash programming operations,
clock setup, recovery-button policy, system reset, watchdog feed, and linker
memory sizes for the target part and board.

`stm32h7_external_basic` is the exception: it is a working STM32H7 +
HyperFlash/HyperRAM port built on the optional drivers in `bootloader/drivers`
(register-level OCTOSPI HyperBus, internal-flash backend, single-bank
bootloader self-update), with the H7 Prototype memory map as defaults. Only the
board pieces (clock tree, OCTOSPI pins/controller init, memory reset lines,
recovery policy, bootloader signature) are weak hooks. Its
`board_sources.cmake` adds the driver sources; a template or board directory may
provide such a file to append to `LAUNCHCORE_BOARD_SOURCES`,
`LAUNCHCORE_BOARD_STORAGE_SOURCES`, `LAUNCHCORE_BOARD_INCLUDE_DIRS` and
`LAUNCHCORE_BOARD_DEFINITIONS`. Host builds use the null HyperBus port; pass
`-DLAUNCHCORE_STM32H7_CMSIS_INCLUDE_DIRS=...` with the ARM toolchain for the
register code. See `docs/stm32h7_hyperbus.md`.
