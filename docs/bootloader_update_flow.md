# Bootloader Update Flow

LaunchCore supports bootloader updates as a separate staged flow from normal
application A/B updates.

1. The application downloads a bundle containing a bootloader image, a
   bootloader-update manifest, and the next application image.
2. The application writes the bootloader image and app image to staging storage
   in chunks through the storage driver.
3. Metadata is marked with `BOOTLOADER_UPDATE_PENDING`.
4. On reset, the current bootloader rereads the staged image in bounded chunks
   and validates the manifest, CRC32, SHA-256, and bootloader-specific signature.
5. Only after the separate bootloader signature succeeds does the current
   bootloader erase/program the protected bootloader region.
6. The current bootloader sets `BOOTLOADER_UPDATE_CONTINUE_APP` and resets.
7. The new bootloader starts, validates the staged application image using its
   normal app image policy, installs or marks it pending, then clears the
   continuation flag.

The streamed bundle API accepts app-only, bootloader-only, and combined
bundles. Use `launchcore_bundle_update_begin/write/finish` in userspace and
`tools/mkbundle.py` when packaging. A combined bundle installs a bootloader only
when its version is newer than `LAUNCHCORE_BOOTLOADER_VERSION`; application
installation is deferred until after the bootloader reset boundary.

The bootloader image and application image intentionally use separate trust
decisions. A valid application signature must not authorize bootloader code, and
a valid bootloader signature must not bypass application image validation.
Neither image must fit in RAM during download or validation.

Hardware ports must implement:

- `platform_verify_bootloader_signature`
- `platform_flash_bootloader_image`
- exact write-protection/option-byte policy for the bootloader region

The default weak implementations fail closed.

## Signing bootloaders with HMAC-SHA256 (optional)

`platform_verify_bootloader_signature(hash, signature, len)` receives the
SHA-256 of the staged bootloader and the bundle's signature bytes. LaunchCore's
opt-in implementation accepts exactly
`HMAC-SHA256(key, SHA-256(bootloader.bin))`, 32 bytes, the same scheme the
H7-Prototype bootloader verifies. Read `docs/security_model.md` first: the
bootloader holds the shared key, so readout protection matters.

Board side:

1. Add `bootloader/src/hmac_sha256.c` and
   `bootloader/src/bootloader_signature_hmac.c` to the bootloader sources
   (`LAUNCHCORE_HMAC_SHA256_SOURCE`, `LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC_SOURCE`
   from `cmake/launchcore_crypto.cmake`) and compile them with
   `LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC=1` (compiler definition or
   `LAUNCHCORE_CONFIG_FILE`).
2. Remove the board's own `platform_verify_bootloader_signature()`.
3. Provide the key: `launchcore_add_bootloader_signing_key(TARGET <bootloader>
   KEY_FILE <path outside the repo>)` generates
   `launchcore_bootloader_signing_key()` in the build tree, or implement that
   function yourself (for example from OTP).

The top-level LaunchCore build does all three with
`-DLAUNCHCORE_BOOTLOADER_SIGNATURE=hmac_sha256
-DLAUNCHCORE_BOOTLOADER_SIGNING_KEY_FILE=<path>`.

Release side:

```sh
tools/sign_bootloader.py keygen --output ~/keys/board_bootloader.key   # once
tools/sign_bootloader.py sign --key-file ~/keys/board_bootloader.key \
    --bootloader build/Bootloader.bin --output build/Bootloader.sig
tools/mkbundle.py --bootloader build/Bootloader.bin --bootloader-version 2 \
    --bootloader-signature build/Bootloader.sig [--app app.launchcore.img] \
    --output build/update.lcbundle
tools/sign_bootloader.py verify --key-file ~/keys/board_bootloader.key \
    --bundle build/update.lcbundle
```

Raise `LAUNCHCORE_BOOTLOADER_VERSION` in the new bootloader and pass the same
number as `--bootloader-version`; a bundle only installs a strictly newer
bootloader.
On a single-bank part (staging and bootloader in the same flash bank, e.g.
STM32H72x/73x) the bootloader cannot execute from the bank while erasing it.
`bootloader/drivers/common/selfupdate.c` with
`bootloader/drivers/stm32h7/stm32h7_selfupdate.c` copies the staged image to
RAM, re-checks the copy's CRC-32 against staging, then erases and programs the
bootloader sector from RAM-resident code with interrupts masked, verifies, and
resets without returning to flash. The new bootloader then performs step 7 on
its own (its version equals the bundle's). Place `.RamFunc*` in RAM in the
bootloader linker script. Details: `docs/stm32h7_hyperbus.md`.
