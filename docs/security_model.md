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
| Someone with a serial cable, USB or the radio link installs their own application | On signing bootloaders, every install path (LCRP recovery, OTA staged install, bundles, delta) and every boot checks an Ed25519 signature by a key built into the bootloader. |
| A bootloader-update bundle replaces the bootloader with a malicious one | The bundle's bootloader is signed over its SHA-256, version and size; an unsigned, re-labelled or foreign bundle is refused before anything is erased. |
| An attacker rewrites external flash (QSPI/HyperFlash) directly, or a slot is corrupted | `LAUNCHCORE_VERIFY_AT_BOOT`: CRC32, SHA-256 and signature of the slot about to run are checked on every boot; a slot that fails is marked bad and the other slot (or recovery) runs. |
| Rollback to an older, correctly signed bootloader | The bootloader version is inside the signed message and bundles install only versions above `LAUNCHCORE_BOOTLOADER_VERSION`. |
| Replaying an old provisioning blob (with a retired E2E key) | Provisioning records carry a signed sequence number; the bootloader accepts only a newer one. |
| Moving one board's provisioning blob to another board | Blobs can be bound to the MCU's unique id (the flash tool does this by default). |
| A random host overwrites device secrets over LCRP | PROV_COMMIT requires a signature by a built-in key on signing bootloaders. |
| Reading device secrets back over LCRP | LCRP has no command that reads the provisioning record; PROV_STATUS reports only its sequence and SHA-256. |
| Someone with the repository signs firmware | The signing key is encrypted (Argon2id + ChaCha20-Poly1305); without the passphrase the key file is useless. |
| Malware or another person on a machine where the passphrase was remembered (`launchcore_keys.py remember`) | Not prevented: anyone using that unlocked login session can read the OS password store entry and sign. The store protects the passphrase at rest (encrypted under the login, locked when logged out) and from other users; remember it only on personal machines and `forget` it before lending or retiring one ([key_management.md](key_management.md#remembering-the-passphrase-os-password-store)). |
| Someone with an ST-Link reads internal flash | Readout protection (RDP level 1 or 2), see below. Public keys are not secret; the provisioning record is. |
| A signature made for one kind of object reused as another | Every signed message starts with a domain string (image, bootloader, provisioning). |
| Malleable or non-canonical signatures | Monocypher's `crypto_ed25519_check()` rejects S >= L and invalid points. |

Not covered:

- **Application rollback** to an older signed image is allowed by design
  (decided for 3.0: no minimum-version or anti-rollback counter). The image
  version is signed, so nothing can relabel an old image as new, but any
  image signed by a trusted key installs. When old images must never run
  again (for example after a security fix), **revoke the key**: rotate to a
  new key, re-sign the current release, and install a bootloader that no
  longer trusts the old key ([key_management.md](key_management.md#revocation)).
- **Confidentiality of the application** in external flash: anyone can read
  a QSPI/HyperFlash chip, and the memory-mapped window. Keep secrets out of
  the image; provision them instead. (OTFDEC on STM32H7 is future work.)
- **Physical attacks** on the MCU (glitching, decapping) beyond what RDP
  offers.
- **A compromised build machine** while the key file is unlocked, or at
  any time on a machine whose OS password store holds the passphrase.

## Signing modes

`LAUNCHCORE_SIGNING` is a build option of the bootloader *and* of the
LaunchCore sources compiled into the application (they must match).

| | Signing bootloader (`LAUNCHCORE_SIGNING=1`, default) | No-sign bench bootloader (`LAUNCHCORE_SIGNING=0`) |
| --- | --- | --- |
| Images | only `LAUNCHCORE_IMAGE_FLAG_SIGNED` images whose `signature_key_id` names a built-in key and whose signature verifies | **every** image, signed (flight releases) or unsigned; signatures are carried but not checked (the bootloader has no keys) |
| Bootloader bundles | 64-byte Ed25519 signature by any built-in key | signature size 0 or 64, not checked |
| Provisioning blobs | signed by a built-in key | signed (not checked) or unsigned |
| Marker | `strings` shows `LAUNCHCORE-SIGNING-ED25519`; LCRP CAPS reports mode 1 and the key ids | `LAUNCHCORE-NO-SIGN-BENCH-BUILD`; CAPS mode 0; CMake prints a warning banner |
| Build | `launchcore_enable_signing(TARGET bl KEYS keys/seds-signing.pub)` | `-DLAUNCHCORE_SIGNING=0`, `launchcore_report_no_sign()` |

Packaging labels no-sign images too: `mkimage.py --no-sign` sets
`LAUNCHCORE_IMAGE_FLAG_NOSIGN` and prints a warning; `inspect_image.py`,
`launchcore_sign.py verify` and the flash tool report the state. An image
packaged without `--no-sign` and not yet signed is "unsigned (not yet
signed)": only a no-sign bootloader runs it. Flight releases (signed) run on
bench boards unchanged, so one set of release artifacts serves both. CRC32 and
SHA-256 are checked on both kinds of bootloader. A no-sign bootloader offers
no protection at all: anyone with the link can install anything.

### Moving a board from no-sign to signing

1. **Wired (factory) flash**: `launchcore_flash.py --stage all` with the
   signing bootloader binary. The SWD stage replaces the bootloader; the
   app stage then needs a signed image.
2. **Bootloader-update bundle**: the running no-sign bootloader accepts any
   bundle, so send the normal signed bundle of the signing bootloader
   (`mkbundle.py --sign-key`) as a bootloader update. After the reset the new
   bootloader runs only signed images: if the board's application is
   unsigned, it falls back to recovery; install a signed application (or
   send a combined bundle with the signed application in the first place).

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

Bootloader `.text` of the BSP templates (arm-none-eabi-gcc 14.3 `-Os
-ffunction-sections`, `--gc-sections`; RFC 8032 test key):

| Template (core) | 2.0.0 | 3.0 no-sign | signing, Monocypher | signing, compact | signing, Monocypher + HASH | signing, compact + HASH |
| --- | --- | --- | --- | --- | --- | --- |
| `stm32g4_internal_basic` (M4) | 8 710 | 8 822 | 20 168 | 15 082 | no HASH | no HASH |
| `stm32h5_internal_basic` (M33) | 8 642 | 8 754 | 20 000 | 14 822 | not measured | not measured |
| `stm32u7_internal_basic` (M33) | 8 642 | 8 754 | 20 004 | 14 822 | not measured | not measured |
| `stm32h7_internal_basic` (M7) | 8 730 | 8 842 | 20 232 | 15 082 | 20 680 | 15 530 |
| `stm32h7_external_basic` (M7) | 15 798 | 15 926 | 27 320 | 22 170 | 27 768 | 22 618 |

(bytes; "+ HASH" links the STM32H735 HAL HASH driver through
`LAUNCHCORE_SHA256_BACKEND=auto`, which costs about 450 bytes more than the
software SHA-256 but hashes in hardware.)

| Ed25519 backend | Flash | Stack | One verification (instructions) | G4 @ 170 MHz | H5 @ 250 MHz | U5 @ 160 MHz | H7 @ 550 MHz |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `monocypher` (default) | ~11.1 KiB | ~2 KiB | 1.7 M | 12-16 ms | 8-11 ms | 13-17 ms | 3-5 ms |
| `compact` (TweetNaCl) | ~6.1 KiB | ~3 KiB | 75 M | 0.55-0.7 s | 0.35-0.5 s | 0.55-0.75 s | 0.15-0.2 s |

Instruction counts come from QEMU (`-icount`, MPS2 Cortex-M4/M33 models);
cycle times assume 1.2-1.6 cycles per instruction on M4/M33 and about 1 on
M7, so read them as estimates. Choose `compact` only where flash is short:
verification time is paid on every boot with `LAUNCHCORE_VERIFY_AT_BOOT`.

Hashing the image on every boot (`LAUNCHCORE_VERIFY_AT_BOOT`, on by default):

| | Software | Hardware |
| --- | --- | --- |
| SHA-256 | 56 instructions/byte: 0.35-0.45 s/MiB on G4, 0.1-0.15 s/MiB on H7 | HASH peripheral (H5, H7x3/H7x5/H730, U5): one 64-byte block per few dozen AHB cycles plus the CPU feeding it; a few ms per MiB (estimate) |
| CRC-32 | 46 instructions/byte: 0.3-0.35 s/MiB on G4, 0.1 s/MiB on H7 | not used yet (the CRC unit could be; see below) |

So a 256 KiB G4 image costs about 0.2 s (Monocypher) or 0.75-0.85 s
(compact) per boot, and a 1 MiB H7 image with the HASH peripheral about
0.1 s plus the external-flash read time, most of it the software CRC-32.

LCRP revision 2 with provisioning adds about 2.3 KiB of code
(`recovery_lcrp.c` 1.8 KiB, `provision.c` 1.0 KiB, `provision_install.c`
0.5 KiB, minus what 2.0 had) and `LAUNCHCORE_PROVISION_MAX_SIZE` + 48 bytes of
RAM in the LCRP instance.

### Hardware crypto per part

From the register descriptions (SVD files) shipped with STM32CubeCLT 1.22:

| Part | HASH (SHA-256) | PKA (ECC) | AES/CRYP |
| --- | --- | --- | --- |
| STM32G474, G491 | no | no | no |
| STM32H723 | no | no | no |
| STM32H730, H735 (H7-Prototype, new RF board) | yes | no | yes |
| STM32H523, H563 | yes | no | no |
| STM32H533, H573 | yes | yes | yes |
| STM32U575 | yes | yes | no |
| STM32U585, U5A9 | yes | yes | yes |

- **HASH** is used automatically (`LAUNCHCORE_SHA256_BACKEND=auto`) on firmware
  builds that pass the STM32 HAL, when the part's device header defines it.
- **PKA** accelerates ECDSA over short-Weierstrass curves such as NIST P-256,
  not Ed25519 (an Edwards curve). Using it would mean a second signature
  algorithm (P-256 keys and signatures for PKA boards, Ed25519 elsewhere),
  and none of the current or planned boards has a PKA (G4, H735). It is not
  implemented; it would save about 10 KiB only on H533/H573/U5 boards.
- **CRC unit**: every STM32 has one that can compute the IEEE CRC-32 LaunchCore
  uses; wiring it in would remove the largest remaining software cost of
  verify-at-boot on H7. Not done in this release.

### Fitting a signing bootloader on G4 boards

The G4 has neither HASH nor PKA, so its signing bootloader is software only:

| Board | Region today | Used today (2.x) | Monocypher signing (+11.3 KiB) | compact signing (+6.3 KiB) |
| --- | --- | --- | --- | --- |
| FlightComputer26 | 16 KiB | ~8.5 KB | ~20 KB: needs 24 KiB | ~15 KB: fits 16 KiB with ~1 KB spare |
| other G4 boards | 16 KiB | measure | grow to 24-32 KiB | fits if today's use is under ~9.5 KB |
| DAQ-Board | 32 KiB | measure | fits if today's use is under ~20 KB | fits |

LCRP revision 2 with provisioning adds another ~2.3-3.3 KiB. Growing a G4
bootloader region to 32 KiB costs 16 KiB of application flash out of
128-512 KiB and keeps the fast backend; `compact` keeps 16 KiB regions but
adds about 0.6 s per boot. The bootloader region and the application link
address change together (bootloader BSP, linker generators, flash profile).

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
