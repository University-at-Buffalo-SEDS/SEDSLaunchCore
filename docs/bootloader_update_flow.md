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

- `platform_flash_bootloader_image`
- exact write-protection/option-byte policy for the bootloader region

The default weak implementations fail closed.

## Bootloader signatures

The staged bootloader must carry an Ed25519 signature by one of the keys built
into the **running** bootloader, over

```
"LCSIG-BOOT-V1" (16 bytes) || SHA-256(bootloader) || u32 version || u32 size
```

where `version` is the bundle's `bootloader_version` (so a signed bootloader
cannot be re-labelled as newer) and `size` its length.
`launchcore_bootloader_update_verify_staged()` checks it after CRC32 and
SHA-256 and before `platform_flash_bootloader_image()`. No-sign bench
bootloaders accept only bundles with `bootloader_signature_size` 0.

```sh
python3 tools/mkbundle.py --bootloader build/Bootloader.bin --bootloader-version 4 \
    --sign-key keys/seds-signing.lckey --output build/boot.lcbundle
python3 tools/launchcore_sign.py verify --pub keys/seds-signing.pub build/boot.lcbundle
```

`mkbundle.py` needs one of `--sign-key`, `--bootloader-signature` (a raw
64-byte signature made elsewhere) or `--no-sign`; `launchcore_sign.py bundle`
signs an existing unsigned bundle. A key rotation uses a transition bundle: the
new bootloader (trusting the new key) signed with the old key
([key_management.md](key_management.md#rotation)).
