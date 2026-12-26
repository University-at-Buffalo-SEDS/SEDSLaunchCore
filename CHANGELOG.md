# Changelog

## Unreleased

- Persistent store: `launchcore_persist_space_strict()` reports the active
  bank's free bytes and what a compaction would leave free (read-only), and
  `launchcore_persist_reserve_strict(min_free, ...)` compacts now when fewer
  than `min_free` bytes are free, so that much of later writes needs no
  compaction. A strict write that runs out of room compacts by itself, and
  that erase stalls code fetches from the flash bank for its duration; a board
  calls the reserve at a quiet time (on the pad) so writes of a later phase
  (in flight) never compact. Same journaled sequence as a write's compaction
  (commit word last; a power cut leaves the old bank, which the boot repair
  keeps). `LAUNCHCORE_PERSIST_RECORD_SPAN(value_size, write_size)` sizes the
  budget. Additive; the bootloader does not use it (docs/persistent_store.md).
- Persistent store: a strict write (set, delete, reserve) no longer reads the
  whole store once per record of the older bank. Its history check ran
  `launchcore_persist_get_strict` for every older record, and each of those
  re-selected the store (both banks erase-checked and scanned): one write on
  a nearly full 8 KiB bank read the flash about 1.18 million times (13.7 MB;
  2 KiB banks: 73,000 times, 0.86 MB), tens to hundreds of milliseconds on a
  microcontroller, for every write including a board's in-flight ones. It
  now scans each bank once into a table of the older bank's keys and applies
  the same per-key checks: 10,187 reads (116 KB) on the 8 KiB bank, 2,516
  (29 KB) on the 2 KiB one. Same results on every image
  (`tests/unit/test_persist_history.c` compares it with the per-record form
  on generated, violating, more-keys-than-the-table and power-cut images);
  more than `LAUNCHCORE_PERSIST_HISTORY_KEYS` (24) keys in the older bank use
  the per-record form. The table is on the stack in a frame smaller than the
  per-record chain, so the deepest stack of a write is unchanged (1,576 B from
  `launchcore_persist_set_strict` at -Os on Cortex-M4/M7/M33) and no RAM is
  added; about 440 B more code. The bootloader does not link the strict
  writers.

## 4.1.0

- Bootloader: a flash ECC double error in any boot-flow read is damage, never
  a hang (docs/flash_ecc.md). On STM32G4, H5, U5 and L5 such a word (left by a
  power loss while it was programmed) raised an NMI, and the startup file's
  handler looped forever: a DAQ board hung on every boot on 2026-09-22 with a
  torn metadata page. `bootloader/src/main.c` now runs every storage read of
  the boot flow inside `launchcore/read_guard.h` and zeroes a read that hit a
  double error, so the caller's damaged-content path runs: the other metadata
  page or the default record, the other slot, a rejected staged image. It
  defines `NMI_Handler`: a double error during a guarded read returns, anything
  else resets (`platform_system_reset()`). Opt out with
  `LAUNCHCORE_BOARD_NMI_HANDLER` (the board's handler then calls
  `launchcore_flash_ecc_nmi()`).
- `launchcore/flash_ecc_chips.h`: the ECC registers of the G4, H5, U5 and L5,
  picked by the CMSIS part macro when the board sets no `LAUNCHCORE_FLASH_ECCR`
  (opt out: `LAUNCHCORE_FLASH_ECC_AUTO 0`). STM32H7 boards opt in with
  `LAUNCHCORE_FLASH_TORN_BUS_FAULT 1` (required on two-copy H7 builds; any
  bus fault in a guarded read, external memory included, then counts as
  damage). The application is unchanged.
- Fix: `launchcore_metadata_read_latest()` returned `ERR_STORAGE` without
  writing its output, and the bootloader ignored the status and booted from an
  uninitialised record (it could adopt an image and commit over intact
  metadata). The output is now the default record on a storage error, and the
  bootloader goes to recovery without committing, as for a failed storage init.
- Known limits (docs/flash_ecc.md, "Limits"): flags are checked once per read
  call, so an earlier ECCC in the same read can hide a later ECCD
  (the CRC/hash still rejects the data); a guarded double error is not checked
  against the read's address, so a code-fetch double error can mark a good
  slot BAD with `LAUNCHCORE_VERIFY_AT_BOOT`; builds without
  `LAUNCHCORE_VERIFY_AT_BOOT` read the vector table unguarded (a torn word
  there resets in a loop); other `launchcore_metadata_read_latest()` callers
  get the default record on `ERR_STORAGE` and some would commit it, so
  external-flash boards must check the status.

## 4.0.0

Breaking: two bootloader copies are the default on every chip.

- `LAUNCHCORE_BOOTLOADER_COPIES` is 1 when the board sets
  `LAUNCHCORE_FIRST_STAGE_HANDOFF` and `LAUNCHCORE_BOOTLOADER_RAM_BASE`. A
  firmware build that sets neither and does not opt out with
  `LAUNCHCORE_BOOTLOADER_COPIES 0` stops with an error, so no board changes how
  it updates without saying so. Host builds (tests, simulators) default to 0.
- Migration: every board adds `#define LAUNCHCORE_BOOTLOADER_COPIES 0` to the
  LaunchCore configuration its bootloader and application include, or sets up
  two copies (`docs/two_bootloader_copies.md`, "Moving a board to LaunchCore
  4"). With two copies the board also says how a torn flash word reads:
  `LAUNCHCORE_FLASH_TORN_BUS_FAULT 1` (STM32H7) or `LAUNCHCORE_FLASH_ECCR`.
- `bootloader/first_stage/stm32h7_first_stage.c` is renamed `first_stage.c`;
  boards that use `launchcore_add_first_stage()` change nothing.
- First stage for every family: `bootloader/first_stage/first_stage.c` with the
  chip values in `first_stage_chips.h` (STM32H7, G4, H5, U5, L5, from RM0468,
  RM0440, RM0481, RM0456, RM0438 and AN2606). `launchcore_add_first_stage()` has
  `CHIP` (default STM32H7) and `SYSTEM_LOADER`. The STM32H7 first stage is
  byte-identical to 3.x.
- STM32G4/H5/U5/L5: a flash word torn by a power loss is a double ECC error
  that raises an NMI, and the read may give the stored data. The first stage
  handles the NMI itself and does not use a copy or mark read while it
  happened; it clears the ECC flags before reading, because a left-over
  single-error flag hides a double error.
- `launchcore/read_guard.h` on those chips: the board sets
  `LAUNCHCORE_FLASH_ECCR` and `LAUNCHCORE_FLASH_ECC_FLAGS` (H5 also
  `LAUNCHCORE_FLASH_ECCC_REG`/`_FLAG`, G4 `LAUNCHCORE_FLASH_ACR`), and its
  `NMI_Handler` calls `launchcore_flash_ecc_nmi()` in bootloader and
  application. The guard clears the flags before reading, flushes the G4 data
  cache, and also checks ECCD itself.
- G4 first stage: the flash data cache is off while it reads.
- `launchcore_add_first_stage()` refuses a stack overlapping the bootloader's
  RAM or the hand-off block.
- `LAUNCHCORE_TARGET_CORTEX_M` replaces `__arm__` tests, so 32-bit ARM Linux
  hosts build as hosts.
- `test_bootloader_copies` runs once per family, with that family's watchdog,
  flash word, torn-word behaviour, ECC flag state (a left-over ECCC hides a
  double error) and the G4 data cache; a power loss tears any word of a write.
  The NMI can also come late, after any of the reads that follow the torn one.
- The first stage reads ECCD before its torn note, so an NMI taken between the
  two reads cannot hide a torn mark.
- An STM32G4 build without `LAUNCHCORE_FLASH_ACR`, or an STM32H5 build without
  `LAUNCHCORE_FLASH_ECCC_REG`, stops with an error (keyed on the CMSIS part
  macro) instead of silently losing the cache flush or the ECCCORR clear.
- LaunchCore's own reference builds (BSP templates, examples) opt out
  explicitly; their two-copy versions are still to come.

## 3.5.0

- Thermal: no pauses while the recovery link is busy. LCRP calls the new
  `launchcore_thermal_boot_link_active()` for every byte it receives and after
  every response, and `launchcore_thermal_boot_poll()` does not pause for
  `LAUNCHCORE_THERMAL_LINK_HOLD_MS` (2 s) after that.
  - `launchcore_thermal_boot_link_quiet()` ends the hold once a whole frame has
    arrived, so pauses still run while a command is handled.
  - A request after more than 2 s of silence can still be cut by a pause. On a
    hot board, start recovery with `launchcore_recover.py
    --wait-for-bootloader`, which repeats INFO until the bootloader answers.
  - Before, a pause (interrupts masked, up to 200 ms) dropped bytes on a polled
    UART without a FIFO, so LCRP recovery kept failing at 90 C and above.
  - Readings, clock steps and the critical power-down are unchanged, and the
    held-off work is not paid back afterwards.
  - Boards without LAUNCHCORE_THERMAL build the same bootloader.
  - Host tests in `test_thermal` and `test_recovery_lcrp_thermal` (the order
    of the link calls around the watchdog feed).

## 3.4.0

Additive: boards that do not compile the new driver build the same bootloader
as with 3.3.0.

- STM32G4 thermal driver (`launchcore/drivers/stm32g4_thermal.h`,
  `bootloader/drivers/stm32g4/stm32g4_thermal.c`, `docs/thermal.md`): ADC1
  temperature sensor with the factory TS_CAL1/TS_CAL2 calibration and VREFINT
  for the real VDDA (never VREFBUF), pause steps only (no clock step), Standby
  with an IWDG wake-up and a `TAMP->BKP23R` marker, and a stop function that
  returns the ADC to reset state before the jump. Host test
  `test_stm32g4_thermal`.

## 3.3.0

Additive and off by default: a board that does not set the new option builds
a byte-identical bootloader to 3.2.0 (checked on the valve board and flight
computer). Applications of 3.2.0 read the new boot-info block as before.

- Thermal protection (`LAUNCHCORE_THERMAL`, `docs/thermal.md`): a governor that
  slows the chip as it heats (90 C), holds it at or below its limit (100 C) and
  speeds it up again as it cools (85 C), and treats 115 C as critical. The
  bootloader runs it from before the clocks go up, through update installs and
  recovery. Powering down at 115 C is the board's choice
  (`LAUNCHCORE_THERMAL_POWER_DOWN`, default off; the weak
  `platform_thermal_may_power_down()` lets a flight computer decline in
  flight); a board that powers down goes back to Standby while the chip is
  still at or above 105 C after a thermal power-down. The governor is in the core library for applications too.
  STM32H7 support in the stm32h7_external_basic template: DTS, half-speed CPU
  with unchanged bus clocks, pauses, Standby with a watchdog wake-up.
- Boot-info 1.1 (`docs/boot_info.md`): the bootloader's thermal state (last and
  hottest temperature, step, flags) appended after the 1.0 fields, on boards
  with thermal protection (`LAUNCHCORE_BOOT_INFO_THERMAL_FIELDS`). Other boards
  and 96-byte reservations publish the 1.0 block (minor version 0).

## 3.2.0

Additive and off by default: a board that does not use the new option builds
the same image as with 3.1.0, and 3.1.0 and 3.2.0 parts work together.

- `FAST_FUNCTIONS` in `launchcore_generate_slot_linker_scripts()` runs functions
  from ITCM by name, without touching their source: generated interrupt handlers
  and the HAL functions behind a DMA transfer (`docs/fast_functions.md`).

## 3.1.0

Everything new is off by default or additive: a board that changes nothing keeps
its memory map, its update flow and its tools. Applications and bootloaders of
3.0.0 and 3.1.0 work together.

- Two bootloader copies (`LAUNCHCORE_BOOTLOADER_COPIES`,
  `docs/two_bootloader_copies.md`): a first stage of less than 1 KiB in sector 0
  that is never updated, a new bootloader starts on trial, and any failure
  before the application confirms it goes back to the old one. STM32H7 with
  external flash. New: `launchcore_add_first_stage()`, `tools/mkbootfactory.py`.
  Boards that move over need SWD once.
- `launchcore_confirm_boot()` also confirms the bootloader on such boards.
- One firmware package for all boards, `.seds` (`docs/seds_package.md`,
  `tools/seds_package.py`). `launchcore_recover.py` and `launchcore_flash.py`
  take it in place of an image; `launchcore_flash.py` also programs `.hex`
  bootloader files.
- Single bootloader on the STM32H7: the self-update tries three times before it
  gives up.
- Combined bootloader-plus-application bundles work on A/B boards without an
  application staging area (external-flash H7): `launchcore_bundle_update_*`
  takes the bundle apart while it arrives and arms both parts in one metadata
  commit. Application-side change only; 3.0.0 bootloaders install the result.
- Fast functions (`launchcore/fast.h`, `docs/fast_functions.md`):
  `LAUNCHCORE_FAST` in front of a function runs it from instruction RAM,
  `LAUNCHCORE_FLASH_FAST` from internal flash, with matching macros for data.
  The slot linker generator gets `FLASH_CODE_REGION`, `FAST_OBJECTS` and
  `FLASH_OBJECTS`.
- Fixed: the SystemInit for XIP applications did not load `.dtcm_data`, so
  variables there had no start value.
- Fixed: after an application-only update, the bootloader built together with
  that application was taken for installed already, and its bundle finished with
  success without installing it. The running bootloader's version now comes from
  the boot-info block.

## 3.0.0

Major release: signed firmware by default (Ed25519, one team-wide key in an
encrypted key file), device provisioning through the bootloader, a generic
bootloader flash tool for internal- and external-flash boards, hardware CRC-32
and SHA-256 on the STM32 CRC unit and HASH peripheral, verify-at-boot,
adoption of newly flashed images and factory images that clear both metadata
pages. The image header layout and version, the metadata format and the
persistent-store layouts are unchanged (`reserved0` became
`signature_key_id`; new flag bits only).

### Breaking changes / migration

Bootloader, application and host tools move to 3.0.0 together; no mixed
2.x/3.0 operation is supported. The first 3.0 bootloader goes onto every
board with a wired (SWD) factory flash. Step-by-step board notes are in
[docs/migration.md](docs/migration.md).

- `LAUNCHCORE_SIGNING` defaults to 1: bootloaders accept only images,
  bundles and provisioning records signed with Ed25519 by a built-in public
  key, and fail to link without a key table
  (`launchcore_enable_signing()`). `LAUNCHCORE_SIGNING=0` is an explicit
  no-sign bench build that checks no signatures, so signed flight releases
  and unsigned images both run on bench boards (marked in the binary, in LCRP
  CAPS and with a CMake warning).
- HMAC-SHA256 bootloader signatures are removed (`hmac_sha256.c`,
  `bootloader_signature_hmac.c`, `sign_bootloader.py`,
  `launchcore_add_bootloader_signing_key()`, the
  `LAUNCHCORE_BOOTLOADER_SIGNATURE*` options) together with
  `platform_verify_bootloader_signature()`.
- Image header `reserved0` is now `signature_key_id`; new flag
  `LAUNCHCORE_IMAGE_FLAG_NOSIGN`; new image statuses `ERR_UNSIGNED`,
  `ERR_SIGNATURE`; update reason `UNSIGNED` (13); recovery
  statuses `SIGNATURE` (7), `ROLLBACK` (8), `DEVICE` (9).
- Bundle bootloader signatures cover the SHA-256, version and size; size 0
  means unsigned. `mkbundle.py --bootloader` needs `--sign-key`,
  `--bootloader-signature` or `--no-sign`.
- `launchcore_storage_layout_t` gains `provision_base`/`provision_size`;
  `launchcore_lcrp_t` gains the provisioning buffer.
- `build.py flash --tool launchcore` takes `--profile`.
- `LAUNCHCORE_SHA256_BACKEND` defaults to `auto` (the HASH peripheral on
  firmware builds given the HAL, when the part has one).
- `LAUNCHCORE_CRC32_BACKEND` defaults to `auto`: firmware builds given the
  CMSIS (or HAL) include directories and the part macro compile
  `crc32_stm32.c` (the CRC unit) instead of `crc32.c`. Board CMake that lists
  core sources swaps `crc32.c` for `crc32_stm32.c` in the bootloader and the
  application (`launchcore_select_crc32_backend()`).
- The bootloader never returns from `main()`; a board whose startup code
  relied on the return (idle loop after `main()`) gets
  `launchcore_recovery_hold()` instead.
- Factory images and factory flashes must clear both metadata pages
  (`mkfactory.py --metadata1-base/--metadata-size`,
  `tools/launchcore_flash_layout.py`); a factory image covering only
  metadata0 can lose to an older record in metadata1.

### Added

- Adoption of a newly flashed image: a valid image in Slot A that the newest
  metadata record does not name (factory or SWD flash over an older record)
  becomes a pending trial instead of going to recovery; signature and
  integrity checks as at boot, bounded by `max_boot_attempts`, never
  re-adopted after its trial failed (`LAUNCHCORE_METADATA_FLAG_SLOT_A/B_TRIAL_FAILED`),
  skipped for blank metadata and while an update or recovery owns the slot.
  Weak policy hook `launchcore_adopt_image_allowed()`. A slot marked bad for
  any other reason (an unsigned, foreign-key or corrupt image flashed over a
  good one) is restored by re-flashing the image the record still names, so a
  board without a recovery link comes back with an SWD flash.
- Team signing key in the repository: `keys/seds-signing.lckey` (encrypted
  with Argon2id and ChaCha20-Poly1305) and `keys/seds-signing.pub` (key id
  `0x8c831a93`, `SHA256:931a838c8477e3bccb9dcf49d8ff39c3`). Only the
  passphrase is secret.
- `launchcore_recovery_hold()`: the bootloader never returns from `main()`;
  it feeds the watchdog and calls `platform_recovery_idle()` while in recovery.
- `mkfactory.py --metadata1-base/--metadata-size`: the factory image covers
  both metadata pages (metadata1 as 0xFF), so flashing it clears a stale record.
- `tools/launchcore_flash_layout.py`: factory erase ranges (both metadata pages
  and the persistent store) and programmer arguments from `board_config.h`.

- Ed25519 verification in `ed25519_verify.c` with two backends: Monocypher
  4.0.2 (default, BSD-2-Clause/CC0, ~11 KiB, milliseconds) and a compact one
  on TweetNaCl (public domain, ~6 KiB, ~0.6 s on a 170 MHz M4) for small
  bootloader regions (`LAUNCHCORE_ED25519_BACKEND`,
  `launchcore_enable_signing(BACKEND compact)`); `signing_policy.c` (application
  and bootloader) and `signing_auth.c` (bootloader). Up to four keys for key
  rotation via transition bundles.
- `LAUNCHCORE_VERIFY_AT_BOOT` (default with signing): CRC32, SHA-256 and
  signature of the slot about to boot on every boot; a confirmed slot that
  fails is marked bad and the other slot boots.
- Staged installs authenticate the staged image before erasing the target.
- Encrypted key files (`tools/launchcore_keyfile.py`,
  `tools/launchcore_keys.py`): Argon2id (or scrypt) + ChaCha20-Poly1305,
  authenticated metadata, passphrase policy, TTY or fd/file/env passphrase
  input; `new`, `info`, `public`, `check-pub`, `rekey`, `add-secret`,
  `export-secret`.
- OS password store for key-file passphrases (`tools/launchcore_keystore.py`,
  `keyring` 25.7.0): `launchcore_keys.py remember/forget`, `info` shows
  whether one is stored; every tool that needs the passphrase tries explicit
  sources, then the store, then the prompt, and offers to save a typed
  passphrase (`[y/N/never]`); `--no-keyring` / `LAUNCHCORE_NO_KEYRING=1`;
  `keyrings.alt` file/registry backends are refused; `rekey` updates the entry.
- `launchcore_keys.py new` writes `<name>.pub` next to the key file; `public`
  defaults to that path (`--output -` prints), refuses an `--output` not
  ending in `.pub`, and never replaces a `.pub` holding another key without
  `--force`.
- `tools/launchcore_sign.py` (sign images and bundles, verify against .pub
  files, build provisioning blobs); `mkimage.py --sign-key/--no-sign`;
  `mkbundle.py --sign-key/--no-sign`; `inspect_image.py` shows the signing
  state.
- Provisioning records (`launchcore/provision.h`, `provision.c`,
  `provision_install.c`): signed, sequence-numbered, optionally bound to the
  MCU UID, stored in internal flash; `launchcore_provision_get()` /
  `launchcore_provision_info()` for applications.
- LCRP revision 2: CAPS, PROV_BEGIN/DATA/COMMIT/STATUS, FINISH stay flag;
  `launchcore_recover.py --caps/--provision/--provision-status`.
- `tools/launchcore_flash.py`: SWD bootloader stage (STM32_Programmer_CLI or
  OpenOCD), LCRP app, provisioning and verification stages, and an opt-in
  protection stage (WRP, RDP 1, and RDP 2 only with a per-board
  `allow_rdp2` and a typed phrase); dry-run mode; JSON board profiles with
  examples.
- `tools/launchcore_venv.py` and pinned `tools/requirements.txt`: tools create
  `.venv` (uv when available) and install their packages on first use
  (`LAUNCHCORE_VENV` to relocate, `LAUNCHCORE_NO_VENV=1` to opt out). A failed
  uv install retries without the uv cache, then with the venv's pip; when
  `uv venv` itself fails the venv is created with `python3 -m venv`.
- Applications link only `signing_policy.c` (flags-only checks) and need
  neither the Ed25519 verifier nor a key table;
  `launchcore_bundle_update_finish()` refuses a bundle the bootloader would
  refuse (unsigned or wrongly sized bootloader signature) before the reset.
- `stm32h7_external_basic`: provisioning region (sector 6) and device UID.
- Hardware CRC-32 (`crc32_stm32.c`, `launchcore/crc32_stm32.h`) on the STM32
  CRC unit of every G4, H5, H7 and U5, register level (CMSIS header only):
  bit-identical to zlib's CRC-32 for any alignment, length and split, about
  50 times faster than the software loop, which removes most of the
  verify-at-boot time on H5/H7/U5 (for example 1 MiB on an H735: about
  0.11 s to about 20 ms). It borrows the unit per call between
  `launchcore_crc32_lock()`/`unlock()` (weak; default masks interrupts) and
  saves and restores the unit's state, so applications that use the CRC unit
  themselves keep working. It self-tests against the software CRC-32 before
  first use and falls back to software on a mismatch;
  `launchcore_crc32_self_test()` and `launchcore_crc32_hardware_active()` for
  board test commands (also in `crc32.c`). About 0.6 KiB of flash.
- CMake: `LAUNCHCORE_CRC32_BACKEND`, `LAUNCHCORE_STM32_CMSIS_INCLUDE_DIRS`,
  `LAUNCHCORE_STM32_DEVICE`, and `LAUNCHCORE_STM32_FAMILY` (the device header
  family checked by both `auto` choices, e.g. `STM32U5` for the `stm32u7_*`
  templates); `launchcore_select_crc32_backend()` and
  `LAUNCHCORE_CRC32_SOFTWARE_SOURCE`/`LAUNCHCORE_CRC32_STM32_SOURCE` for board
  CMake.
- `cortex_m/dwt_tick.c` uses 32-bit arithmetic only (no 64-bit division),
  for bootloaders that use it as `HAL_GetTick()`; the porting guide explains
  why a per-call counter is not a bootloader time base.
- Key passphrases may contain short words in addition to the five words of
  three or more letters.
- The vendored TweetNaCl builds without warnings on GCC 15.
- The HASH SHA-256 backend passes runs of whole blocks from word-aligned
  buffers to the HAL in one call instead of one call per 64-byte block, and
  the validation chunk buffers are word aligned.
- Docs: security model (including hardware crypto per part, bootloader sizes
  with the CRC unit and HASH, verify-at-boot time estimates per template, why
  the H5's SHA-512 is not used for Ed25519, and how G4 boards fit a signing
  bootloader), key management (one team-wide key by default;
  revocation as the rollback mitigation, no anti-rollback counter),
  provisioning, flashing; porting guide sections for signing, provisioning,
  STM32H735 boards and external-memory flashing.
- Tests: RFC 8032 vectors, every signing accept/refuse case on every
  install and boot path, key rotation, boot fallback, no-sign policy,
  provisioning on both builds, LCRP revision 2 over pipes, external-flash
  flashing on the H7 route table, key files, signing tools cross-checked by
  the C verifier, flash tool, venv bootstrap; the CRC-unit backend against a
  register-level model of the unit (known answers, random data at every
  alignment and split, state restore, locking, self-test fallback) and the
  signing and LCRP golden tests on it.

## 2.0.0

Major release for the H7-Prototype bring-up and the boards moving with it:
A/B safety fixes for every board, SHA-256 that fails closed, board-overridable
configuration, and opt-in STM32H7 HyperBus drivers, routing storage, LCRP
recovery, HMAC bootloader signatures, a boot-info block and support for
execute-in-place applications that update their own flash. The image header
format, metadata format and persistent-store layouts for 4-, 8- and 16-byte
write units are unchanged.

### Breaking changes / migration

Bootloader and application must move to 2.0.0 together. Step-by-step board
notes, including which board files can be deleted, are in
[docs/migration.md](docs/migration.md) (H7-Prototype:
[docs/stm32h7_hyperbus.md](docs/stm32h7_hyperbus.md)).

- `launchcore_sha256_final()` and `launchcore_sha256()` return `bool`. Board
  SHA-256 backends with the old `void` signature (`sha256_hardware.c`) no
  longer compile; replace them with `sha256_stm32_hal.c` or return `false` on
  any error.
- `storage.c` is now only the storage driver dispatch and no longer falls back
  to a RAM mock; the host mock moved to `storage_mock.c`. Boards drop their
  `storage_dispatch.c` and compile `storage.c` (never both).
- `mkimage.py --check-vectors` defaults to `error`: a misaligned vector table
  fails packaging instead of warning (`warn`/`off` opt out).
- The default Cortex-M33 image header and vector alignment are `0x400` (was
  `0x200`) in `launchcore_get_default_image_header_size()`, the linker
  generators and `mkimage.py --cpu cortex-m33`. M33 boards relying on the old
  default must pass `HEADER_SIZE 0x200` explicitly.
- Images whose header `slot_base_addr` is not the base of the slot holding
  them are refused by `launchcore_update_finish()` and at boot; package A/B
  images per slot (`mkimage.py --slot-base`).
- `launchcore_update_begin()` returns `LAUNCHCORE_ERR_BAD_STATE` while an
  unconfirmed image is on trial and the other slot holds the confirmed
  fallback; confirm the running image before starting an OTA.

### Safety fixes (all boards)

- Refuse images linked for another slot, in `launchcore_update_finish()` and
  on every boot (`launchcore_boot_check_slot()`, new update reason
  `LAUNCHCORE_UPDATE_REASON_SLOT_MISMATCH` = 12).
- Choose the update target from the running image
  (`launchcore_metadata_running_slot()`, `launchcore_metadata_update_target()`):
  `update_begin()` and bundle installs never target the running slot (for
  example after a recovery install), and never overwrite the confirmed
  fallback while an image is on trial.
- `launchcore_confirm_boot()` confirms the running image instead of a stale
  `active_slot` (a second update was never confirmed), leaves a finished but
  not yet booted update in place, and skips the metadata write when the
  running image is already confirmed.
- SHA-256 failures fail closed: every validation path (boot, update finish,
  recovery and staged installs, bundles, bootloader manifests, delta hashing,
  HMAC) treats a `false` return as a failure regardless of the digest bytes,
  and images, bundles, bootloader manifests and delta headers declaring an
  all-zero hash are refused. Every SHA-256 context is finished on error paths,
  so a hardware backend's lock is always released.
- Persistent store: on 32-byte flash words (STM32H7) the bank commit word has
  its own write unit and records start at offset 64; before, every bank commit
  failed. Layouts for write units up to 16 bytes are byte-identical.

### Porting and integration

- Every `launchcore/config.h` option has an `#ifndef` default, and
  `LAUNCHCORE_CONFIG_FILE` names an optional board header included first, so
  boards no longer shadow `config.h`.
- Per-slot application linker scripts with named RAM regions
  (`launchcore_generate_slot_linker_scripts()`). Both generators take
  `VECTOR_COUNT` to derive the vector alignment (and the slot generator's
  default header size); new helper `launchcore_get_vector_table_alignment()`.
- Cortex-M7 defaults to a `0x400` image header; Cortex-M4 (STM32G4) keeps
  `0x200`. STM32H5 (149 entries) and STM32U5 (142 entries) tables need
  `0x400`.
- `mkimage.py --elf` takes the vector count from the linked ELF's
  `.isr_vector` section or vector-table symbol and refuses an ELF linked for a
  different `--vector-table` (a slot A link packaged for slot B).
  `--vector-count` now follows `--check-vectors` too.
- A BSP board directory may provide `board_sources.cmake` to add sources,
  include directories and definitions.

### New opt-in components

Nothing changes for boards that do not enable them.

- Routing storage driver (`storage_route.c`) composing backends by address,
  with per-route flash geometry checks, no re-programming of a program unit,
  and lazy erase-on-first-write for large slots.
- LCRP recovery protocol core (`recovery_lcrp.c`, `LAUNCHCORE_RECOVERY_LCRP=1`)
  with board read/write/clock hooks and the listen-after-reset window, plus the
  host tool `tools/launchcore_recover.py`.
- STM32 HAL hardware SHA-256 backend (`sha256_stm32_hal.c`) for U5, H5 and H7
  with lock hooks; `LAUNCHCORE_SHA256_BACKEND=stm32_hal`.
- HMAC-SHA256 bootloader signature verification
  (`LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC=1`, keys via
  `launchcore_add_bootloader_signing_key()`) and `tools/sign_bootloader.py`.
- STM32H7 drivers (`bootloader/drivers/`): HyperBus HyperFlash storage backend
  and HyperRAM init with configurable device parameters, internal-flash
  backend, single-bank sector-0 bootloader self-update from RAM, DWT tick,
  Cortex-M7 cache/MPU shutdown before the jump, and PWR/clock setup.
- The `stm32h7_external_basic` BSP template is a working HyperBus port with the
  H7-Prototype memory map (slots executing in place from HyperFlash, vector
  table at +0x400), storage composed through `storage_route.c`, and boot info
  published before the jump.
- Versioned bootloader-to-application boot-info block (`boot_info.c`,
  `boot_info_read.c`).
- Execute-in-place applications: a flash writer (`xip_flash_writer.c`) that
  programs and erases the flash the application runs from in short ITCM
  slices, bound to LaunchCore's HyperBus driver by default; an optional
  `SystemInit` (`system_xip.c`); and `tools/check_section_isolation.py`
  (`launchcore_check_section_isolation()`), a disassembly check that
  RAM-resident code never reaches the flash. It treats `ldr{.w} pc, [sp], #4`
  (GCC's single-register `pop {pc}`) as a return and reports `ldm`/`ldmdb`
  loads of PC that are not a `pop`.

### Documentation

- New: `docs/migration.md`, `docs/stm32h7_hyperbus.md`,
  `docs/xip_applications.md`, `docs/boot_info.md` and `docs/storage.md`.
  The recovery-protocol, security-model, image-format, porting, memory-map
  and update-flow docs cover the new components, vector-table alignment and
  header sizes.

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
