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
| Adoption (`launchcore_adopt_flashed_image`) | an image in Slot A that the newest metadata record does not name (factory/SWD flash) gets header, slot base, CRC32, SHA-256 and signature before it becomes a **pending** trial; anything that fails stays unnamed and is rejected at boot |
| Bootloader update (`launchcore_bootloader_update_verify_staged`) | CRC32, SHA-256, Ed25519 over `{SHA-256, version, size}` |
| Provisioning (`launchcore_provision_install`) | structure, signature, device binding, sequence |
| Application (`launchcore_update_finish`) | flags-only signing policy, so an OTA is refused early; the bootloader decides |

The bootloader verifies signatures in `signing_auth.c` and `ed25519_verify.c`
(Monocypher 4.0.2, BSD-2-Clause/CC0, vendored in `third_party/monocypher`).
The application links only `signing_policy.c` and never needs a key.

Adoption gives SWD access nothing it did not have: a signing bootloader adopts
only images signed by a built-in key, which an OTA would also install, and
only as a pending trial that the application must confirm. It never marks an
image confirmed, and an image that used up its trial is not adopted again.
Older versions are adopted (rollbacks are allowed);
`launchcore_adopt_image_allowed()` is the hook for a minimum version.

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

Bootloader `.text` of the BSP templates (arm-none-eabi-gcc 14.3
`MinSizeRel` (`-Os`), `-ffunction-sections`, `--gc-sections`,
`--specs=nosys.specs`; RFC 8032 test key), in bytes. "CRC unit" builds pass
the CMSIS headers (`LAUNCHCORE_CRC32_BACKEND=auto` picks `crc32_stm32.c`),
"HASH" builds the HAL HASH driver (`LAUNCHCORE_SHA256_BACKEND=auto` picks
`sha256_stm32_hal.c`). Parts: G491 for `stm32g4_*`, H523 for `stm32h5_*`,
H735 for `stm32h7_*`, U585 for `stm32u7_*` (`LAUNCHCORE_STM32_FAMILY=STM32U5`).

| Template (core) | 2.0.0 | 3.0 no-sign | Monocypher, software | + CRC unit | + HASH | + CRC unit + HASH |
| --- | --- | --- | --- | --- | --- | --- |
| `stm32g4_internal_basic` (M4) | 8 710 | 8 822 | 20 168 | 20 784 | no HASH | no HASH |
| `stm32g4_external_basic` (M4) | | | 20 168 | 20 784 | no HASH | no HASH |
| `stm32h5_internal_basic` (M33) | 8 642 | 8 754 | 20 000 | 20 608 | 20 416 | 21 024 |
| `stm32h5_external_basic` (M33) | | | 20 000 | 20 608 | 20 416 | 21 024 |
| `stm32h5_single_slot_external_stage` (M33) | | | 19 956 | 20 564 | 20 372 | 20 980 |
| `stm32h7_internal_basic` (M7) | 8 730 | 8 842 | 20 232 | 20 848 | 20 744 | 21 296 |
| `stm32h7_external_basic` (M7) | 15 798 | 15 926 | 27 320 | 27 936 | 27 768 | 28 384 |
| `stm32u7_internal_basic` (M33) | 8 642 | 8 754 | 20 004 | 20 612 | 20 500 | 21 108 |
| `stm32u7_external_basic` (M33) | | | 20 004 | 20 612 | 20 500 | 21 108 |

| Template | compact, software | + CRC unit | + CRC unit + HASH |
| --- | --- | --- | --- |
| `stm32g4_internal_basic` / `stm32g4_external_basic` | 15 082 | 15 634 | no HASH |
| `stm32h5_internal_basic` | 14 822 | 15 430 | 15 846 |
| `stm32h7_internal_basic` | 15 082 | 15 698 | 16 146 |
| `stm32h7_external_basic` | 22 170 | 22 786 | 23 234 |
| `stm32u7_internal_basic` | 14 822 | 15 430 | 15 930 |

The CRC unit costs about 0.6 KiB (driver, save/restore for a shared unit,
self-test); the HASH peripheral about 0.4-0.5 KiB with its HAL driver. Before
this change the "+ HASH" builds were 20 360 (H5), 20 680 (H7 internal),
27 768 (H7 external) and 20 452 (U7) bytes; the software builds are unchanged.

| Ed25519 backend | Flash | Stack | One verification (instructions) | G4 @ 170 MHz | H5 @ 250 MHz | U5 @ 160 MHz | H7 @ 550 MHz |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `monocypher` (default) | ~11.1 KiB | ~2 KiB | 1.7 M | 12-16 ms | 8-11 ms | 13-17 ms | 3-5 ms |
| `compact` (TweetNaCl) | ~6.1 KiB | ~3 KiB | 75 M | 0.55-0.7 s | 0.35-0.5 s | 0.55-0.75 s | 0.15-0.2 s |

Instruction counts come from QEMU (`-icount`, MPS2 Cortex-M4/M33 models);
cycle times assume 1.2-1.6 cycles per instruction on M4/M33 and about 1 on
M7, so read them as estimates. Choose `compact` only where flash is short:
verification time is paid on every boot with `LAUNCHCORE_VERIFY_AT_BOOT`.

### Verify-at-boot time

`LAUNCHCORE_VERIFY_AT_BOOT` (on by default) reads the image once and runs
CRC-32 and SHA-256 over it, then checks one signature. QEMU counts
instructions but cannot model the peripherals, so the hardware rows are
analytic estimates from the reference manuals:

| Per MiB of image | Software | Hardware |
| --- | --- | --- |
| CRC-32 | 46 instructions/byte: 0.3-0.35 s on G4, 0.2-0.25 s on H5, 0.3-0.4 s on U5, 0.1 s on H7 | CRC unit: one 32-bit word per 4 AHB cycles (1 cycle/byte), plus the CPU loop and a lock/save/restore window per call (about 0.25-0.5 cycle/byte with 256-byte validation chunks): 8-9 ms on G4 (170 MHz), 5-6 ms on H5 (250 MHz), 8-10 ms on U5 (160 MHz), 4.5-6 ms on H7 (AHB4 at 275 MHz) |
| SHA-256 | 56 instructions/byte: 0.35-0.45 s on G4, 0.25-0.3 s on H5, 0.4-0.5 s on U5, 0.1-0.15 s on H7 | HASH: 66 AHB cycles per 64-byte block plus the CPU feeding 16 words through the HAL (about 2-3.3 cycles/byte): 10-14 ms on H5, 16-22 ms on U5, 7.5-9.5 ms on H7; no HASH on G4 and H723/H725 |
| Reading the image | internal flash about 1-2 cycles/byte (G4 9-12 ms, H5 4-6 ms, U5 6-10 ms, H7 2-4 ms); external HyperFlash on H7 10-20 ms | same |

Estimated verify-at-boot time per template (Monocypher; images of 256 KiB on
G4, 1 MiB elsewhere):

| Template | Before (software CRC-32) | With the CRC unit |
| --- | --- | --- |
| `stm32g4_*` (256 KiB, no HASH) | 0.18-0.22 s | 0.1-0.13 s (SHA-256 in software is now most of it) |
| `stm32h5_*` with HASH | 0.23-0.28 s | 28-37 ms |
| `stm32h5_*` without the HAL (software SHA-256) | 0.48-0.58 s | 0.27-0.33 s |
| `stm32u7_*` (U5 part) with HASH | 0.37-0.44 s | 43-59 ms |
| `stm32h7_internal_basic` (H735, HASH) | 0.11-0.12 s | 17-25 ms |
| `stm32h7_external_basic` (H735, HASH, HyperFlash) | 0.12-0.14 s | 25-41 ms |
| STM32H723/H725 boards (no HASH) | 0.21-0.27 s | 0.11-0.17 s |

With the `compact` Ed25519 backend add its verification time from the table
above instead of Monocypher's; it then dominates. The CRC unit's one-time
self-test costs about 0.1 ms per boot.

### Hardware crypto per part

From the register descriptions (SVD files) and CMSIS device headers shipped
with STM32CubeCLT 1.22 and the boards' drivers:

| Part | CRC unit (CRC-32) | HASH (SHA-256) | HASH SHA-512 | PKA (ECC) | AES/CRYP |
| --- | --- | --- | --- | --- | --- |
| STM32G474, G491 | yes | no | no | no | no |
| STM32H723, H725 | yes | no | no | no | no |
| STM32H730, H733, H735 (H7-Prototype, new RF board) | yes | yes | no | no | yes |
| STM32H503 | yes | yes | no | no | no |
| STM32H523, H563 | yes | yes | yes | no | no |
| STM32H533, H573 | yes | yes | yes | yes | yes |
| STM32U575 | yes | yes | no | yes | no |
| STM32U585, U5A9 | yes | yes | no | yes | yes |

- **CRC unit** is used automatically (`LAUNCHCORE_CRC32_BACKEND=auto`) on
  firmware builds given the CMSIS (or HAL) headers: every family above has the
  same unit, with a programmable polynomial and bit reversal, so it computes
  exactly zlib's CRC-32. It is checked against the software CRC-32 before its
  first use and on demand (`launchcore_crc32_self_test()`); see
  [porting_guide.md](porting_guide.md#hardware-crc-32-stm32-crc-unit).
- **HASH** is used automatically (`LAUNCHCORE_SHA256_BACKEND=auto`) on firmware
  builds that pass the STM32 HAL, when the part's device header defines it.
- **SHA-512 on the HASH peripheral** exists only on the larger STM32H5 parts
  (H523/H533/H563/H573: a four-bit HASH `ALGO` field; the H503, U5 and H7
  HASH stop at SHA-256). It is not
  used: Ed25519 hashes only R, A and the 56-112-byte signed message, two
  SHA-512 blocks (a few thousand cycles, under 0.5 % of a Monocypher
  verification and less of a compact one), and using it would mean replacing
  Monocypher's internal SHA-512 with H5-only code that shares the HASH
  peripheral with the SHA-256 backend.
- **PKA** accelerates ECDSA over short-Weierstrass curves such as NIST P-256,
  not Ed25519 (an Edwards curve). Using it would mean a second signature
  algorithm (P-256 keys and signatures for PKA boards, Ed25519 elsewhere),
  and none of the current or planned boards has a PKA (G4, H735). It is not
  implemented; it would save about 10 KiB only on H533/H573/U5 boards.

### Fitting a signing bootloader on G4 boards

The G4 has neither HASH nor PKA, so its signing bootloader hashes and
verifies in software (its CRC-32 can use the CRC unit, for about 0.6 KiB):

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

## CRC-32 backends

CRC-32 is an integrity check against corruption (flash, transfer), not a
security boundary: images are authenticated by SHA-256 and Ed25519. The
software (`crc32.c`) and CRC-unit (`crc32_stm32.c`) backends return identical
values; the CRC-unit backend checks the unit against the software CRC-32
before using it and falls back to software if they disagree. SHA-256 and the
signature are checked independently of the CRC, so even a unit that failed
after its self-test could at worst make a good image fail its CRC check, never
make a modified image pass.

## HMAC-SHA256 (removed in 3.0)

2.0 offered an HMAC-SHA256 bootloader-bundle check whose key sat in every
bootloader: anyone who read one board at RDP 0 could sign for all of them,
and the same key had to be on every build machine in plaintext. 3.0 removes
it rather than deprecating it: Ed25519 covers the same bundles with a public
key, the only user (H7-Prototype) moves to 3.0 with the rest of the stack,
and keeping a second scheme would leave a weaker path in every bootloader
that compiled it. See [migration.md](migration.md).
