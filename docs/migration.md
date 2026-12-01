# Migrating boards from LaunchCore 1.1.0 to 2.0.0

Everything new is opt-in. A board that only bumps its LaunchCore pin keeps its
current behaviour, except for the changes under "Behaviour changes", which
apply to every board, and the board files that must go (a `void`
`sha256_hardware.c` no longer compiles; `storage_dispatch.c` and
`storage.c` must not both be compiled), listed under "What boards can delete". Bootloader and application must be updated
together, as always, because both read and write the shared metadata.

## Behaviour changes for every board

- **`mkimage.py` refuses a misaligned vector table.** `--check-vectors` now
  defaults to `error` (was `warn`): packaging fails when the vector table at
  `--vector-table` is not aligned to its size rounded up to a power of two
  (min 128 bytes), e.g. an STM32H5/U5 table (142-149 entries, needs `0x400`)
  behind a `0x200` header. A failing board either raises its header to the
  required size (bootloader BSP `BOARD_VECTOR_TABLE`/`IMAGE_HEADER_BYTES`, the
  app linker origin and `VECT_TAB_OFFSET` together) or, for an unusual layout
  only, passes `--check-vectors warn` or `off`. Boards that already pass
  `--check-vectors error` see no change. Passing `--elf $<TARGET_FILE:app>` is
  recommended: the count then comes from the ELF's `.isr_vector` section
  instead of an estimate, and a slot A link packaged for slot B is refused.
  An explicit `--vector-count` now follows `--check-vectors` too.
- **Cortex-M33 defaults to a `0x400` header.** `launchcore_get_default_image_header_size()`,
  the generators' `CPU cortex-m33` and `mkimage.py --cpu cortex-m33` now give
  `0x400` (header size and vector alignment), so STM32H5/U5 layouts get a valid
  table without passing it explicitly. Boards that pass `HEADER_SIZE`,
  `--header-size`, or define `<prefix>_IMAGE_HEADER_BYTES`/`<prefix>_VECTOR_TABLE`
  are unaffected, as are Cortex-M4 (STM32G4, `0x200`) and Cortex-M7 boards. An
  M33 board that relied on the `0x200` default with a table of at most 128
  entries now fails configure; pass `HEADER_SIZE 0x200` with `VECTOR_COUNT <n>`
  (or `VECTOR_ALIGNMENT 0x200`) to keep its layout.

- **Images must match their slot.** `launchcore_update_finish()` returns
  `LAUNCHCORE_ERR_BAD_IMAGE`, and the bootloader refuses to boot from any slot,
  when the image header's `slot_base_addr` is not the base of the slot holding
  the image (new update reason `LAUNCHCORE_UPDATE_REASON_SLOT_MISMATCH` = 12).
  Package A/B images per slot (`mkimage.py --slot-base`).
- **The update target follows the running image.** `launchcore_update_begin()`
  and bundle installs no longer pick the running slot after a recovery install,
  and return `LAUNCHCORE_ERR_BAD_STATE` while an unconfirmed pending image is on
  trial and the other slot holds the confirmed fallback. Confirm the running
  image before starting an OTA. Helpers: `launchcore_metadata_running_slot()`,
  `launchcore_metadata_update_target()`.
- **`launchcore_confirm_boot()` confirms the running image.** It previously
  confirmed `active_slot`, which after the first update named the old image,
  so a second update was never confirmed. It no longer confirms or cancels a
  finished update that has not booted yet, and it skips the metadata write when
  the running image is already confirmed.
- **SHA-256 failures fail closed.** `launchcore_sha256_final()` and
  `launchcore_sha256()` return `bool`; a `false` return fails validation on
  every path whatever the digest bytes, and any image, bundle, bootloader
  manifest or delta header declaring an all-zero hash is refused. Custom
  SHA-256 backends must return `false` on any error.
- **No mock storage in firmware.** `storage.c` is only the driver dispatch. With
  no driver registered every storage call fails with
  `LAUNCHCORE_STORAGE_ERR_INIT` (it used to fall back to a 16 MiB RAM mock,
  which also made firmware that compiled `storage.c` unlinkable).
- **Persistent store on 32-byte flash words.** With
  `persistent_data_write_size = 32` the bank commit word now has its own write
  unit (offset 32) and records start at offset 64; before, the commit write was
  unaligned and every bank commit failed. Layouts for write sizes 4, 8 and 16
  are byte-identical to before.

## What boards can delete

| Board file | Replacement |
| --- | --- |
| `Bootloader/storage_dispatch.c` (DAQ, FC, Actuator, H7) | compile `bootloader/src/storage.c` instead. Never compile both: they define the same functions. |
| `Bootloader/sha256_hardware.c` (DAQ, FC, H7; required: the old `void launchcore_sha256_final` no longer matches the header, which now returns `bool`) | `bootloader/src/sha256_stm32_hal.c` (set `LAUNCHCORE_HARDWARE_SHA256_SOURCE` to it, and use it in the application too). H7: rename `board_sha256_lock/unlock` to `launchcore_sha256_lock/unlock`, or define `LAUNCHCORE_SHA256_BOARD_LOCK_COMPAT=1`. |
| LCRP code in `Bootloader/recovery_transport.c` (Actuator, H7) | `bootloader/src/recovery_lcrp.c` with `LAUNCHCORE_RECOVERY_LCRP=1`; the board keeps only UART init and `launchcore_lcrp_board_port()` (read byte with timeout, write, flush, ms clock, reset). Actuator keeps `LAUNCHCORE_LCRP_WRITE_ALIGN=8` (default); H7 sets `16u`. See [recovery_protocol.md](recovery_protocol.md). |
| `tools/launchcore_recover.py` (Actuator, H7) | LaunchCore's `tools/launchcore_recover.py` (H7: pass `--slot-base 0x90040000` to refuse wrong-slot images before opening the port). |
| `Bootloader/include_override/launchcore/config.h` (H7) | `-DLAUNCHCORE_BOOTLOADER_VERSION=<n>u` on all LaunchCore sources, or `LAUNCHCORE_CONFIG_FILE="board_launchcore_config.h"`. |
| HMAC code in `Bootloader/platform.c` (H7) | `bootloader/src/hmac_sha256.c` + `bootloader/src/bootloader_signature_hmac.c` with `LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC=1` and a key from `launchcore_add_bootloader_signing_key()`; `tools/sign_bootloader.py`. Existing H7 signatures stay valid. |

## H7-Prototype

[stm32h7_hyperbus.md](stm32h7_hyperbus.md) has the file-by-file table. In
short:

- `Bootloader/hyperbus.c/.h`, `hyperflash_backend.h`, `hyperflash_boot.c` ->
  `bootloader/drivers/hyperbus/` (portable flash/RAM logic over `hb_port_*`
  hooks) + `bootloader/drivers/stm32h7/hyperbus_stm32h7.c` (OCTOSPI registers).
  `hb_flash_probe()`/`hb_ram_configure()` take a params pointer (NULL = the
  S26HL512T/IS66WVH64M8 values).
- `Bootloader/storage_board.c` -> `stm32h7_flash_storage.c` +
  `stm32h7_flash_hw.c` (internal flash), `hyperflash_storage.c` (HyperFlash),
  composed by `storage_route.c` with lazy HyperFlash erase (the template's
  `storage_external_flash.c` is the reference table). The erase-request
  emulation goes away.
- `Bootloader/platform.c`: DWT `HAL_GetTick` -> `cortex_m/dwt_tick.c`; clock
  setup -> `stm32h7/stm32h7_clock.c`; cache/MPU off before the jump ->
  `cortex_m/cortex_m7_cache.c`; vector checks -> `drivers/app_vector.h`;
  sector-0 self-update -> `common/selfupdate.c` + `stm32h7/stm32h7_selfupdate.c`
  (now verifies and resets from RAM instead of returning into the rewritten
  flash; the new bootloader continues the bundle on reset). Keep the board
  pins, reset lines and `MX_OCTOSPI1/2_Init` as the template's board hooks.
- `Bootloader/board_platform.h` DTCM mailbox -> boot-info block
  ([boot_info.md](boot_info.md)): `LAUNCHCORE_BOOT_INFO_ENABLE=1`,
  `LAUNCHCORE_BOOT_INFO_PLATFORM_HOOK=1`, `LAUNCHCORE_BOOT_INFO_ADDR=0x20000000u`;
  the template's `platform_boot_info_fill()` stores the HyperBus probe results
  (tag "H7HB"). The application uses `launchcore_boot_info_read()`.
- `App/Src/hyperflash_app.c` -> `update_lib/src/xip_flash_writer.c`,
  `xip_flash_writer_cortexm.c`, `xip_flash_hyperbus.c` (override
  `launchcore_xip_yield` for ThreadX and `launchcore_xip_millis` with
  `HAL_GetTick`); `App/Src/system_xip.c` -> `update_lib/src/system_xip.c`;
  `tests/test_itcm_isolation.py` -> `tools/check_section_isolation.py` /
  `launchcore_check_section_isolation()` in `cmake/launchcore_xip.cmake`.
- `cmake/linker/app.ld.in` and `h7_slot_link()` ->
  `launchcore_generate_slot_linker_scripts(... SLOTS A B CPU cortex-m7 ...)`
  (example in the porting guide); package with `mkimage.py --cpu cortex-m7`.
- `App/Src/ota_stream.c`: the `safe_target()` confirm-before-OTA workaround
  can go; `launchcore_update_begin()` targets the right slot and refuses only
  while the running image is an unconfirmed trial with a confirmed fallback.
