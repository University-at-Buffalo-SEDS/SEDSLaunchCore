# Security Model

LaunchCore 3.0 authenticates everything the bootloader installs or runs with
Ed25519 signatures. The bootloader holds public keys only; the private key
lives in a passphrase-encrypted key file committed to the board repository
([key_management.md](key_management.md)). Device secrets that must not be in
a shared image (the vehicle's SEDSnet end-to-end key, for example) are
installed per board by the bootloader into internal flash
([provisioning.md](provisioning.md)), where readout protection covers them.

## Threats and what answers them

| Threat | Answer |
| --- | --- |
| Someone with a serial cable, USB or the radio link installs their own application | Every install path (LCRP recovery, OTA staged install, bundles, delta) and every boot checks an Ed25519 signature by a key built into the bootloader. |
| A bootloader-update bundle replaces the bootloader with a malicious one | The bundle's bootloader is signed over its SHA-256, version and size; an unsigned, re-labelled or foreign bundle is refused before anything is erased. |
| An attacker rewrites external flash (QSPI/HyperFlash) directly, or a slot is corrupted | `LAUNCHCORE_VERIFY_AT_BOOT`: CRC32, SHA-256 and signature of the slot about to run are checked on every boot; a slot that fails is marked bad and the other slot (or recovery) runs. |
| Rollback to an older, correctly signed bootloader | The bootloader version is inside the signed message and bundles install only versions above `LAUNCHCORE_BOOTLOADER_VERSION`. |
| Replaying an old provisioning blob (with a retired E2E key) | Provisioning records carry a signed sequence number; the bootloader accepts only a newer one. |
| Moving one board's provisioning blob to another board | Blobs can be bound to the MCU's unique id (the flash tool does this by default). |
| A random host overwrites device secrets over LCRP | PROV_COMMIT requires a signature by a built-in key on signing bootloaders. |
| Reading device secrets back over LCRP | LCRP has no command that reads the provisioning record; PROV_STATUS reports only its sequence and SHA-256. |
| Someone with the repository signs firmware | The signing key is encrypted (Argon2id + ChaCha20-Poly1305); without the passphrase the key file is useless. |
| Someone with an ST-Link reads internal flash | Readout protection (RDP level 1 or 2), see below. Public keys are not secret; the provisioning record is. |
| A signature made for one kind of object reused as another | Every signed message starts with a domain string (image, bootloader, provisioning). |
| Malleable or non-canonical signatures | Monocypher's `crypto_ed25519_check()` rejects S >= L and invalid points. |

Not covered:

- **Application rollback** to an older signed image is not prevented (the
  image version is signed, but the bootloader does not keep a minimum
  version). Revoke the key instead when an old image must never run again
  (see [key_management.md](key_management.md#revocation)).
- **Confidentiality of the application** in external flash: anyone can read
  a QSPI/HyperFlash chip, and the memory-mapped window. Keep secrets out of
  the image; provision them instead. (OTFDEC on STM32H7 is future work.)
- **Physical attacks** on the MCU (glitching, decapping) beyond what RDP
  offers.
- **A compromised build machine** while the key file is unlocked.

## Signing modes

`LAUNCHCORE_SIGNING` is a build option of the bootloader *and* of the
LaunchCore sources compiled into the application (they must match).

| | Signing bootloader (`LAUNCHCORE_SIGNING=1`, default) | No-sign bench bootloader (`LAUNCHCORE_SIGNING=0`) |
| --- | --- | --- |
| Images | only `LAUNCHCORE_IMAGE_FLAG_SIGNED` images whose `signature_key_id` names a built-in key and whose signature verifies | only images **without** `LAUNCHCORE_IMAGE_FLAG_SIGNED` (signed ones are refused: a flight image never runs on a bench board by accident) |
| Bootloader bundles | 64-byte Ed25519 signature by any built-in key | signature size 0 only |
| Provisioning blobs | signed by a built-in key | unsigned only |
| Marker | `strings` shows `LAUNCHCORE-SIGNING-ED25519`; LCRP CAPS reports mode 1 and the key ids | `LAUNCHCORE-NO-SIGN-BENCH-BUILD`; CAPS mode 0; CMake prints a warning banner |
| Build | `launchcore_enable_signing(TARGET bl KEYS keys/flight.pub)` | `-DLAUNCHCORE_SIGNING=0`, `launchcore_report_no_sign()` |

Packaging labels no-sign images too: `mkimage.py --no-sign` sets
`LAUNCHCORE_IMAGE_FLAG_NOSIGN` and prints a warning; `inspect_image.py`,
`launchcore_sign.py verify` and the flash tool report the state. An image
packaged without `--no-sign` and not yet signed is "unsigned (not yet
signed)": only a no-sign bootloader runs it.

### Moving a board from no-sign to signing

1. **Wired (factory) flash**: `launchcore_flash.py --stage all` with the
   signing bootloader binary. The SWD stage replaces the bootloader; the
   app stage then needs a signed image.
2. **Bootloader-update bundle**: the running no-sign bootloader accepts only
   an unsigned bundle, so package the *signing* bootloader with
   `mkbundle.py --no-sign` (and no `--app`, or an unsigned app it would
   still accept) and send it as a bootloader update. After the reset the
   new bootloader refuses unsigned images: install a signed application
   next (recovery or OTA).

Going back from signing to no-sign is only possible over SWD (a signing
bootloader never accepts an unsigned bundle).

## What is checked where

| Path | Checks |
| --- | --- |
| LCRP install (`launchcore_recovery_install_finish`) | header, slot base, CRC32, SHA-256, signature policy; LCRP also refuses a wrong slot base at the first DATA |
| Staged install (OTA, bundles: `launchcore_install_staged_application`) | the staged copy is authenticated **before** the target slot is erased; the installed copy must match it byte for byte in the header |
| Boot (`launchcore_boot_check_slot`) | signing policy always; with `LAUNCHCORE_VERIFY_AT_BOOT` (default with signing) CRC32 + SHA-256 + signature of every slot before it runs, not only pending ones; failures fall back to the other slot |
| Bootloader update (`launchcore_bootloader_update_verify_staged`) | CRC32, SHA-256, Ed25519 over `{SHA-256, version, size}` |
| Provisioning (`launchcore_provision_install`) | structure, signature, device binding, sequence |
| Application (`launchcore_update_finish`) | flags-only signing policy, so an OTA is refused early; the bootloader decides |

The bootloader verifies signatures in `signing_auth.c` and `ed25519_verify.c`
(Monocypher 4.0.2, BSD-2-Clause/CC0, vendored in `third_party/monocypher`).
The application links only `signing_policy.c` and never needs a key.

### Signed messages

```
image       "LCSIG-IMAGE-V1" || header bytes 0..95
bootloader  "LCSIG-BOOT-V1"  || SHA-256(bootloader) || u32 version || u32 size
provision   "LCSIG-PROV-V1"  || blob without its 64-byte signature
```

Domains are NUL padded to 16 bytes. Header bytes 0..95 cover the image hash,
size, version, flags, slot base, vector table, load and entry addresses,
minimum bootloader version and `signature_key_id`. A key id is the first four
bytes (little endian) of SHA-256 of the public key.

## Costs

Measured with arm-none-eabi-gcc 14.3 `-Os -ffunction-sections`,
`--gc-sections`, on the BSP templates (bootloader `.text`):

| Template (core) | 2.0.0 | 3.0 no-sign | 3.0 signing |
| --- | --- | --- | --- |
| `stm32g4_internal_basic` (M4) | 8 710 B | 8 834 B | 20 168 B |
| `stm32h5_internal_basic` (M33) | 8 642 B | 8 766 B | 19 992 B |
| `stm32u7_internal_basic` (M33) | 8 642 B | 8 766 B | 19 988 B |
| `stm32h7_internal_basic` (M7) | 8 730 B | 8 854 B | 20 232 B |
| `stm32h7_external_basic` (M7) | 15 798 B | 15 938 B | 27 320 B |

Ed25519 verification adds about 11.1 KiB of flash (field arithmetic, SHA-512,
the base-point table) and needs about 2 KiB of stack
(`crypto_eddsa_check_equation` 1 088 B plus callees). LCRP revision 2 with
provisioning adds about 2.3 KiB of code (`recovery_lcrp.c` 1.8 KiB,
`provision.c` 1.0 KiB, `provision_install.c` 0.5 KiB, minus what 2.0 had) and
`LAUNCHCORE_PROVISION_MAX_SIZE` + 48 bytes of RAM in the LCRP instance.

Time, from instruction counts under QEMU (`-icount`, MPS2 Cortex-M4/M7/M33
models; cycles depend on flash wait states and caches, so read these as
estimates):

| Operation | Instructions | G4 @ 170 MHz | H5 @ 250 MHz | U5 @ 160 MHz | H7 @ 550 MHz |
| --- | --- | --- | --- | --- | --- |
| One Ed25519 verification | 1.7 M | 12-16 ms | 8-11 ms | 13-17 ms | 3-5 ms |
| Software SHA-256 | 56 / byte | 0.35-0.45 s/MiB | 0.25-0.3 s/MiB | 0.4-0.5 s/MiB | 0.1-0.15 s/MiB |
| Software CRC-32 | 46 / byte | 0.3-0.35 s/MiB | 0.2-0.25 s/MiB | 0.3-0.4 s/MiB | 0.1 s/MiB |

So `LAUNCHCORE_VERIFY_AT_BOOT` costs one pass over the image per boot (for a
256 KiB G4 image about 0.2 s; for a 1 MiB H7 image about 0.25 s plus the
external-flash read time). The STM32 HASH peripheral backend
(`sha256_stm32_hal.c`, H5/H7/U5) removes most of the SHA-256 share. Boards
that cannot afford it set `LAUNCHCORE_VERIFY_AT_BOOT=0`: pending images are
still fully verified, confirmed ones get the header and policy check only,
which no longer detects external flash rewritten behind the bootloader's
back.

## Readout protection with this key model

The bootloader holds no secret that can sign anything: reading it out gives
an attacker the public keys and nothing else. What RDP protects now is the
**provisioning record** (device secrets such as the E2E key) and the
persistent store, both in internal flash.

| Level | What it gives here | Can go back? | Cost |
| --- | --- | --- | --- |
| 0 | Nothing. Anyone with SWD reads the provisioning record and can rewrite the bootloader (including its public keys) and option bytes. | n/a | n/a |
| WRP on the bootloader sectors | The bootloader (and its keys) cannot be erased or overwritten by firmware bugs or a wrong tool. Bootloader updates over the air need WRP removed first (bench only). | yes, over SWD | bundles that update the bootloader retry until WRP is removed |
| 1 | Debugger, RAM boot and the system bootloader cannot read internal flash: the provisioning record and persistent store stay secret, and the bootloader cannot be replaced without a full erase. LCRP recovery and OTA keep working. | yes: going back to 0 **mass-erases internal flash**, including the provisioning record (that is the point) | re-flash and re-provision after a regression; back up calibration first |
| 2 | Everything level 1 gives, plus SWD/JTAG disabled forever and option bytes frozen. No physical-access path to the MCU's flash remains except the bootloader's own (signed) update paths. | **never** | a bootloader bug that breaks LCRP and OTA, or a lost signing key, means a new MCU |

Recommended for flight boards: signing bootloader, WRP on the bootloader
sectors and RDP level 1, applied by `launchcore_flash.py --protect rdp1
--apply-protection` after bring-up. Level 2 is available but strictly opt-in
per board: the board profile must set `"allow_rdp2": true` and the operator
must type `PERMANENTLY LOCK <board-name>`; see
[flashing.md](flashing.md#protection). Nothing in LaunchCore applies
protection by default.

External flash is outside RDP. Keep secrets out of images; use provisioning.

## SHA-256 backends

The default SHA-256 is portable software (`sha256.c`). The optional STM32 HASH
peripheral backend (`sha256_stm32_hal.c`) produces the same digests. Both
report failure explicitly: `launchcore_sha256_final()` and
`launchcore_sha256()` return `false` on any error (and write an all-zero
digest), and every caller (image validation on boot, `update_finish`,
recovery install and staged install, bundle and bootloader-artifact checks,
delta hashing, key ids) treats a `false` return as a validation failure
whatever the digest bytes are. In addition, no image, bundle, bootloader
manifest, or delta header may declare an all-zero hash: such headers are
refused before any hashing, so a forced hash failure can never match a
crafted header. A failing hash makes `launchcore_public_key_id()` return 0,
which matches no key. The backend serialises users through
`launchcore_sha256_lock()`/`launchcore_sha256_unlock()` (see
`docs/porting_guide.md`).

## HMAC-SHA256 (removed in 3.0)

2.0 offered an HMAC-SHA256 bootloader-bundle check whose key sat in every
bootloader: anyone who read one board at RDP 0 could sign for all of them,
and the same key had to be on every build machine in plaintext. 3.0 removes
it rather than deprecating it: Ed25519 covers the same bundles with a public
key, the only user (H7-Prototype) moves to 3.0 with the rest of the stack,
and keeping a second scheme would leave a weaker path in every bootloader
that compiled it. See [migration.md](migration.md).
