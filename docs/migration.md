# Migrating boards from LaunchCore 2.0.0 to 3.0.0

3.0.0 is a major release: signatures are on by default. Bootloader,
application and host tools move together (the whole stack is updated at once;
no mixed 2.x/3.0 operation is supported).

## Installing 3.0 on a board: wired factory flash

The first 3.0 bootloader goes onto every board over the wire (SWD with
STM32_Programmer_CLI, st-flash, OpenOCD or J-Link; the ROM DFU loader with
BOOT0 where the board has it), as a full factory flash: bootloader, signed
application image, both metadata pages erased and the persistent store erased
unless it is deliberately kept. It cannot arrive over the air or over LCRP:

- 2.x bootloader-update bundles carry an HMAC signature (or none), 3.0
  bundles an Ed25519 signature over a different message, and several boards
  (DAQ among them) never used bootloader bundles at all;
- a 3.0 signing bootloader refuses the unsigned 2.x application, so the
  bootloader and a signed application have to be written together;
- a 2.x factory image covers only metadata0; a record an older firmware left
  in metadata1 (any sequence above 1) wins over the factory record and names
  an image that is no longer in Slot A. The 3.0 factory flow erases both
  metadata pages (step 8 below), and a 3.0 bootloader would also adopt the
  new image ([Adoption](#adoption-of-newly-flashed-images)), but a 2.x
  bootloader does neither.

External-flash boards (H7) use `launchcore_flash.py --stage all`: the SWD
stage writes the bootloader and erases the metadata sectors, LCRP then
installs the signed application and the provisioning record
([flashing.md](flashing.md)). After this first wired flash, application
updates (OTA, LCRP) and later bootloader-update bundles signed with the team
key work as before.

## What every board must do

1. **Choose a signing mode** ([porting_guide.md](porting_guide.md#signatures-required-decision)).
   `LAUNCHCORE_SIGNING` now defaults to `1`, so a board that only bumps its
   pin fails to link its bootloader (`launchcore_signing_public_keys`
   undefined) until it either:
   - creates a key file and builds the bootloader with
     `launchcore_enable_signing(TARGET <bootloader> KEYS keys/seds-signing.pub)`, or
   - builds bootloader and application with `LAUNCHCORE_SIGNING=0` (bench
     boards only).
   Small bootloader regions (STM32G4 boards at 16 KiB) need either a larger
   region (24-32 KiB, default backend) or `BACKEND compact`; see
   [security_model.md](security_model.md#fitting-a-signing-bootloader-on-g4-boards).
2. **Add the new sources**: `signing_policy.c` (bootloader and application),
   `signing_auth.c` (bootloader), `provision.c` (bootloader and application),
   `provision_install.c` (bootloader, with LCRP). Boards using
   `launchcore_core` from LaunchCore's CMake get them automatically.
3. **Sign images and bundles** in the release flow:
   `launchcore_sign.py image --key-file keys/seds-signing.lckey <images>` (or
   `mkimage.py --sign-key`), `mkbundle.py --sign-key` for bootloader bundles.
   `mkbundle.py` with `--bootloader` now needs one of `--sign-key`,
   `--bootloader-signature` or `--no-sign`.
4. **Remove HMAC**: `hmac_sha256.c`, `bootloader_signature_hmac.c`,
   `launchcore/hmac_sha256.h`, `LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC`,
   `launchcore_add_bootloader_signing_key()`,
   `launchcore_bootloader_signing_key()`, `tools/sign_bootloader.py` and the
   CMake cache variables `LAUNCHCORE_BOOTLOADER_SIGNATURE`/
   `LAUNCHCORE_BOOTLOADER_SIGNING_KEY_FILE` are gone, and so is the platform
   hook `platform_verify_bootloader_signature()` (delete board definitions;
   the core verifies bundles itself). Old `*.key` HMAC files can be deleted
   after the switch; they no longer protect anything.
5. **Add a provisioning region** (optional but recommended) to the storage
   layout (`provision_base`, `provision_size`, internal flash) and a
   `launchcore_platform_device_uid()`; move per-vehicle secrets such as the
   SEDSnet E2E key out of the image into a provisioning entry
   ([provisioning.md](provisioning.md)).
6. **Flash through the bootloader** with `tools/launchcore_flash.py` and a
   board profile ([flashing.md](flashing.md)), or keep a board script and
   call `launchcore_recover.py` with `--provision`.
7. **Use the hashing hardware** (recommended; verify-at-boot reads and checks
   the whole image on every boot): in the bootloader and the application,
   replace `crc32.c` with `crc32_stm32.c` (every G4/H5/H7/U5; CMSIS header
   only) and, on parts with HASH (H5, H730/H733/H735, U5), `sha256.c` or a
   board `sha256_hardware.c` with `sha256_stm32_hal.c`. Boards using
   LaunchCore's CMake get both from the `auto` backends; boards listing
   sources use `launchcore_select_crc32_backend()` and
   `launchcore_select_sha256_backend()`
   ([porting_guide.md](porting_guide.md#hardware-crc-32-stm32-crc-unit)).

8. **Factory flash clears both metadata pages**: pass `--metadata1-base
   <metadata1> --metadata-size <page>` to `mkfactory.py`, and erase both
   metadata pages (and, by default, the persistent store) before writing the
   factory image with every programmer; copy
   `tools/launchcore_flash_layout.py` into the board
   ([flashing.md](flashing.md#factory-images-on-internal-flash-boards)).
9. **Give the bootloader a real `HAL_GetTick()`** (DWT, `dwt_tick.c`) instead
   of a per-call counter ([porting_guide.md](porting_guide.md#bootloader-time-base)).

## Team key and passphrase

One Ed25519 key signs every board's bootloaders, images and provisioning
blobs ([key_management.md](key_management.md)):

- `keys/seds-signing.pub` (key id `0x8c831a93`, fingerprint
  `SHA256:931a838c8477e3bccb9dcf49d8ff39c3`) is copied into each board
  repository and built into every signing bootloader
  (`launchcore_enable_signing(TARGET <bootloader> KEYS keys/seds-signing.pub)`).
  `launchcore_keys.py check-pub --key-file keys/seds-signing.lckey --pub
  <board>/keys/seds-signing.pub` confirms a copy belongs to the key.
- `keys/seds-signing.lckey` is the private key, encrypted (Argon2id +
  ChaCha20-Poly1305). Only its passphrase is secret; never copy the key out
  decrypted. Boards sign with the LaunchCore checkout's file (or the one given
  with `--key-file`).
- The passphrase comes from, in order: `--passphrase-fd`/`--passphrase-file`
  or `LAUNCHCORE_KEY_PASSPHRASE_FD`/`_FILE`, the OS password store, then the
  terminal prompt. On a personal machine, `launchcore_keys.py remember
  --key-file keys/seds-signing.lckey` stores it once (macOS Keychain, Windows
  Credential Manager, Linux Secret Service); `forget` removes it, `info`
  shows whether it is stored, `--no-keyring` or `LAUNCHCORE_NO_KEYRING=1`
  ignores it. A typed passphrase that opens the key is offered for saving
  (`[y/N/never]`). Never remember it on shared lab machines, CI runners or
  build servers.
- Simulator and CI builds do not need the passphrase: boards' simulator
  builds create a throwaway test key in the build tree and refuse it outside
  simulator builds.
- The tools that need `cryptography`, `argon2-cffi` and `keyring` create a
  pinned `.venv` on first use (`uv` when installed, else `python3 -m venv`;
  `LAUNCHCORE_VENV=DIR` to relocate, `LAUNCHCORE_NO_VENV=1` to manage
  packages yourself).

## Adoption of newly flashed images

A 3.0 bootloader compares the image hash in Slot A's header with the hash the
newest metadata record names ([boot_flow.md](boot_flow.md#adopting-a-newly-flashed-image)):

- A **different, valid** image (header, slot base, CRC-32, SHA-256 and, on a
  signing bootloader, a signature by a built-in key) is adopted as a
  **pending** trial with `boot_attempts` 0. The application's
  `launchcore_confirm_boot()` confirms it as after an OTA; an application-only
  SWD flash of a signed image therefore needs no metadata erase.
- An image that uses up `max_boot_attempts` without confirming marks the slot
  bad with `LAUNCHCORE_METADATA_FLAG_SLOT_A_TRIAL_FAILED` and is never adopted
  again (no boot loop); flashing a different image starts a new trial.
- A slot marked bad for any other reason (an unsigned, foreign-key or corrupt
  image flashed over a good one) is restored by re-flashing the image the
  record still names: it is adopted again as a pending trial, so a board
  without a recovery link comes back with an SWD flash.
- Unsigned or foreign-key images (on signing bootloaders) and corrupt or
  wrong-slot images (on every build) are never adopted; the slot is rejected
  and the bootloader holds in recovery.
- Adoption is skipped for blank metadata (external-flash factory flow: wait
  in recovery), while an update or recovery owns the slot, while another slot
  is pending, and when the weak `launchcore_adopt_image_allowed()` hook says
  no (the place for an anti-rollback floor; by default older images are
  adopted).
- Adoption never marks an image confirmed and gives SWD access nothing it did
  not already have.

## Behaviour changes

- Images carry `signature_key_id` where `reserved0` was (the header layout and
  version are otherwise unchanged); `LAUNCHCORE_IMAGE_FLAG_SIGNED` (bit 2) is
  now meaningful and `LAUNCHCORE_IMAGE_FLAG_NOSIGN` (bit 5) is new.
- Signing bootloaders refuse unsigned images on every path; no-sign
  bootloaders check no signatures and run signed (flight) and unsigned images
  alike; `launchcore_update_finish()` refuses early what a signing bootloader
  would refuse (`LAUNCHCORE_ERR_BAD_IMAGE`).
- The bootloader adopts a valid image in Slot A that the newest metadata
  record does not name (factory or SWD flash over existing metadata) as a
  pending trial instead of rejecting it
  ([boot_flow.md](boot_flow.md#adopting-a-newly-flashed-image)). A confirmed
  slot whose header hash differs from the record is not booted on no-sign
  builds either.
- `main()` never returns: after `launchcore_recovery_run()` the bootloader
  holds in `launchcore_recovery_hold()` (feeds the watchdog, calls
  `platform_recovery_idle()`).
- `launchcore_dwt_tick_t` keeps 32-bit fields (`last`, `ms`, `cycles`); no
  64-bit division.
- Application rollback to an older image signed by a trusted key is allowed
  (no minimum version); revoke the key when old images must never run.
- One team-wide signing key (`keys/seds-signing.lckey`/`.pub`) is the
  documented default for every board; per-vehicle E2E keys are named secrets
  in it, installed by provisioning.
- `LAUNCHCORE_VERIFY_AT_BOOT` (default on with signing) verifies the full
  image on every boot and falls back to the other slot when a confirmed image
  fails; set it to 0 to keep 2.x boot times (see the costs in
  [security_model.md](security_model.md#costs)).
- Bundles may have `bootloader_signature_size` 0 (no-sign); the signature
  covers the bundle's bootloader version and size, not only its hash.
- New statuses: `LAUNCHCORE_UPDATE_REASON_UNSIGNED` (13);
  `LAUNCHCORE_RECOVERY_ERR_SIGNATURE` (7), `_ROLLBACK` (8), `_DEVICE` (9).
- LCRP revision 2 (frame format unchanged): opcodes 7-11 and FINISH's stay
  flag; revision 1 hosts keep working. `launchcore_lcrp_t` grew by the
  provisioning buffer (`LAUNCHCORE_PROVISION_MAX_SIZE` + 48 bytes;
  `LAUNCHCORE_LCRP_PROVISION=0` removes it).
- `launchcore_storage_layout_t` has two new trailing fields; designated
  initialisers need no change.
- `tools/launchcore_flash.py` is a real tool now; `build.py flash --tool
  launchcore` needs `--profile`.
- Host tools that need packages create `.venv` (git-ignored) on first use;
  set `LAUNCHCORE_NO_VENV=1` to manage packages yourself.

## H7-Prototype

- Replace `hmac_sha256 bootloader_signature_hmac` in `cmake/launchcore_h7.cmake`
  with `signing_policy signing_auth provision provision_install` and
  `launchcore_add_bootloader_signing_key(...)` with
  `launchcore_enable_signing(TARGET ${H7_BOOTLOADER} KEYS keys/seds-signing.pub)`;
  drop `LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC` from
  `Bootloader/board_launchcore_config.h`.
- `config/dev_bootloader_signing.key` and `tools/flight_keys.py`'s HMAC key
  checks are replaced by `keys/*.lckey` + `keys/*.pub`; a development key file
  can stay in the repository too (it is encrypted), with its passphrase in
  the bring-up notes, while flight bootloaders are built with the flight
  `.pub` only.
- `config/dev_e2e.key` / `--key-file` compiled into the app become a
  provisioning entry (`e2e-key=secret:e2e`); the app reads it with
  `launchcore_provision_get(LAUNCHCORE_PROVISION_TAG_E2E_KEY, ...)`. This also
  answers the open question about the E2E key in HyperFlash being outside RDP.
- `./build.py flash` maps onto `launchcore_flash.py` with a profile like
  `examples/flash_profiles/stm32h7_hyperflash.flash.json` (sector 6 for the
  provisioning record); `./build.py protect` onto `--protect`.
- Add the slot images' signing step before `ota` and `flash`.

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
