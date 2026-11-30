# Changelog

## Unreleased

Safety fixes (all boards; see [docs/migration.md](docs/migration.md)):

- Refuse images whose header `slot_base_addr` names another slot, in
  `launchcore_update_finish()` and on every boot (`launchcore_boot_check_slot()`,
  new update reason `LAUNCHCORE_UPDATE_REASON_SLOT_MISMATCH`).
- Choose the update target from the running image
  (`launchcore_metadata_running_slot()`, `launchcore_metadata_update_target()`):
  `update_begin()` no longer targets the running slot after a recovery install,
  and refuses to overwrite the confirmed fallback while an image is on trial.
- `launchcore_confirm_boot()` confirms the running image instead of a stale
  `active_slot`, and leaves a finished but not yet booted update in place.
- Persistent store: give the bank commit word its own write unit on 32-byte
  flash words (STM32H7), where every bank commit used to fail. Layouts for
  write sizes up to 16 bytes are unchanged.
- Finish every SHA-256 context on validation error paths, so a hardware
  backend's lock is always released.
- SHA-256 failures fail closed: `launchcore_sha256_final()` and
  `launchcore_sha256()` now return `bool`, every validation path treats `false`
  as a failure regardless of the digest bytes, and images, bundles, bootloader
  manifests and delta headers declaring an all-zero hash are refused. Board
  copies of `sha256_hardware.c` with the old `void` signature no longer compile
  against this header; replace them with `sha256_stm32_hal.c`.

- `mkimage.py` refuses a misaligned vector table by default
  (`--check-vectors` now defaults to `error`; `warn`/`off` opt out). The entry
  count comes from `--vector-count`, the new `--elf` option (size of the
  `.isr_vector` section or `g_pfnVectors` symbol, which must also be linked at
  `--vector-table`), or an estimate from the payload.

Porting and integration:

- The default image header for Cortex-M33 is `0x400` (was `0x200`), matching
  the 142-149 entry STM32H5/U5 vector tables; Cortex-M4 (STM32G4) keeps `0x200`
  and Cortex-M7 keeps `0x400`.
- `launchcore_generate_linker_scripts()` and
  `launchcore_generate_slot_linker_scripts()` take `VECTOR_COUNT` to derive the
  vector alignment (and the slot generator's default header size) from the
  part's table; new helper `launchcore_get_vector_table_alignment()`.

- Every `launchcore/config.h` option has an `#ifndef` default, and
  `LAUNCHCORE_CONFIG_FILE` names an optional board header included first.
- `storage.c` is only the driver dispatch; the host RAM mock moves to
  `storage_mock.c`, so boards can drop their `storage_dispatch.c`.

New opt-in components (nothing changes for boards that do not enable them):

- Routing storage driver (`storage_route.c`) composing backends by address,
  with per-route flash geometry checks, no re-programming of a program unit, and
  lazy erase-on-first-write for large slots.
- LCRP recovery protocol core (`recovery_lcrp.c`) with board read/write/clock
  hooks and the listen-after-reset window, plus `tools/launchcore_recover.py`.
- STM32 HAL hardware SHA-256 backend (`sha256_stm32_hal.c`) for U5, H5 and H7
  with lock hooks; `LAUNCHCORE_SHA256_BACKEND=stm32_hal`.
- HMAC-SHA256 bootloader signature verification
  (`LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC=1`) and `tools/sign_bootloader.py`.
- STM32H7 drivers (`bootloader/drivers/`): HyperBus HyperFlash storage backend
  and HyperRAM init with configurable device parameters, internal-flash
  backend, single-bank sector-0 bootloader self-update from RAM, DWT tick,
  Cortex-M7 cache/MPU shutdown before the jump, and PWR/clock setup. The
  `stm32h7_external_basic` template now uses them with the H7 prototype's memory
  map and a 0x400 image header.
- Versioned bootloader-to-application boot-info block (`boot_info.c`,
  `boot_info_read.c`).
- Per-slot application linker scripts with named memory regions
  (`launchcore_generate_slot_linker_scripts()`); 0x400 header default for
  Cortex-M7 and vector-alignment checks in `mkimage.py`.
- XIP application support: a flash writer that programs and erases the flash
  the application executes from in short ITCM slices, `system_xip.c`, and
  `tools/check_section_isolation.py`.
- `check_section_isolation.py` treats `ldr{.w} pc, [sp], #4` (the
  single-register `pop {pc}` encoding GCC emits for LR-only frames) as a
  return instead of an unverifiable indirect branch, and now reports
  `ldm`/`ldmdb` loads of PC that are not `pop` (non-SP base, no writeback,
  decrement-before).
- Docs and the CMake header-size comment: STM32H5 (149 entries) and STM32U5
  (142 entries) vector tables need a `0x400` header, not the `0x200`
  Cortex-M33 default; STM32G4 fits `0x200`.

## 1.1.0

- Add opt-in strict persistent journal inspection (`launchcore_persist_probe_strict`), which reports a
  damaged or foreign bank as CORRUPT instead of treating it as empty.
- Add strict journal reads and writes (`launchcore_persist_get_strict`, `launchcore_persist_set_strict`,
  `launchcore_persist_delete_strict`) and explicit first-use provisioning
  (`launchcore_persist_provision_virgin_strict`).
- Add `launchcore_persist_repair_interrupted_strict`, which repairs a store left by a write interrupted
  by power loss, or by bytes from an older flash layout, without dropping any record a write reported
  as stored.
- The legacy persistent-store API and the image format are unchanged.

## 1.0.0

- Generate bootloader and application linker scripts from the board BSP layout.
- Build bootloader-only, firmware-only, combined factory, and OTA artifacts.
- Support dual-slot, delta-only, external-staging, and recovery-stream update layouts.
- Preserve application settings in bootloader-managed, power-loss-safe storage.
- Validate Cortex-M application vectors and safely restore interrupt state during handoff.
- Report RAM first, followed by readable bootloader, firmware, and total flash usage.
- Provide streamed application and bootloader updates with interruption-safe host tests.
