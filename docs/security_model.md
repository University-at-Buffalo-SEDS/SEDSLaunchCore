# Security Model

## Integrity

LaunchCore checks CRC32 and SHA-256 on every application image and on staged
bootloader images, and CRCs on metadata. These catch corruption, not attackers:
anyone who can write a bundle can also write a matching CRC and hash. The image
header reserves signature storage, but application images are not
authenticated today. Production builds should add application signature checks
and reject unsigned firmware.

## Bootloader update signatures

A bootloader update replaces the code that decides what runs, so it has its own
check: `platform_verify_bootloader_signature(hash, signature, len)` runs after
the staged bootloader's CRC32 and SHA-256 match the manifest and before
`platform_flash_bootloader_image()`. `hash` is the SHA-256 of the staged
bootloader bytes; `signature` and `len` come from the bundle header (up to 64
bytes, written by `tools/mkbundle.py --bootloader-signature`).

The default is fail-closed: the weak definition in `bootloader_update.c` and the
template ports return `false`, so a board that does nothing never accepts a
bootloader update.

### Optional HMAC-SHA256 verifier

LaunchCore ships one opt-in verifier, the scheme the H7-Prototype bootloader
already uses:

```
signature = HMAC-SHA256(key, SHA-256(bootloader.bin))     32 bytes, 32-byte key
```

- `bootloader/src/hmac_sha256.c`: `launchcore_hmac_sha256()` (RFC 2104, tested
  against RFC 4231), `launchcore_ct_equal()` (constant-time compare), and
  `launchcore_verify_bootloader_signature_hmac(hash, sig, len, key, key_len)`.
  It accepts only a 32-byte signature, a key of at least 16 bytes that is not
  all 0x00 or all 0xFF (blank flash or OTP), and never accepts when the
  computed MAC is all zeros (the SHA-256 backend's error marker, so a hash
  peripheral fault cannot validate an all-zero signature).
- `bootloader/src/bootloader_signature_hmac.c`: compiled with
  `LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC=1` it defines
  `platform_verify_bootloader_signature()` with the key returned by the board's
  `launchcore_bootloader_signing_key(&len)`; otherwise it is empty.
- `tools/sign_bootloader.py`: `keygen` writes a fresh random key file (64 hex
  digits, mode 600, never overwrites without `--force`); `sign` writes the
  32-byte signature file for `mkbundle.py --bootloader-signature`; `verify`
  checks a signature or a finished bundle.

### Getting the key into the build without committing it

Keep the key file outside the repository (or in an ignored path; `*.key` is
ignored here). `cmake/launchcore_crypto.cmake` provides
`launchcore_add_bootloader_signing_key(TARGET <bootloader> KEY_FILE <file>)`,
which turns the key file into a C file in the build tree that defines
`launchcore_bootloader_signing_key()`, and warns when the key file sits inside
the source tree. Pass the path at configure time (for example
`-DMY_BOARD_SIGNING_KEY_FILE=$HOME/keys/board.key`) or from CI secrets. The
build directory then contains the key, and so does the bootloader binary: treat
both as secret. A board may instead implement
`launchcore_bootloader_signing_key()` itself, for example reading OTP.

### What HMAC does and does not give you

HMAC is a shared-secret MAC, not a public-key signature:

- The same key signs and verifies. Every bootloader built for the board carries
  the key in flash, so anyone who can read that flash (debug port, readout
  protection level 0, a flash dump of a recovered board) can sign bootloaders
  for every board sharing the key. Enable readout protection (RDP level 1 or
  higher, or the family's equivalent) and lock the debug port on flight
  hardware, and consider a key per board or per vehicle.
- Anyone with the key file can sign. Store it like a password, never in the
  repository, and keep a backup: losing it means bootloaders can only be
  replaced over SWD.
- It authenticates the bootloader image only. The application keeps its own
  validation; a valid bootloader signature does not authorize an application.
- It does not stop rollback to an older correctly signed bootloader beyond the
  `LAUNCHCORE_BOOTLOADER_VERSION` comparison bundles already perform.

Boards that need signatures the device cannot forge (the verifier holding only
a public key) must implement `platform_verify_bootloader_signature()` with an
asymmetric scheme such as Ed25519 or ECDSA P-256; the 64-byte signature field
fits both.

## SHA-256 backends

The default SHA-256 is portable software (`sha256.c`). The optional STM32 HASH
peripheral backend (`sha256_stm32_hal.c`) produces the same digests. Both
report failure explicitly: `launchcore_sha256_final()` and
`launchcore_sha256()` return `false` on any error (and write an all-zero
digest), and every caller (image validation on boot, `update_finish`,
recovery install and staged install, bundle and bootloader-artifact checks,
delta hashing, HMAC signature verification) treats a `false` return as a
validation failure whatever the digest bytes are. In addition, no image,
bundle, bootloader manifest, or delta header may declare an all-zero hash: such
headers are refused before any hashing, so a forced hash failure can never
match a crafted header. The backend
serialises users through `launchcore_sha256_lock()`/`launchcore_sha256_unlock()`
(see `docs/porting_guide.md`).
