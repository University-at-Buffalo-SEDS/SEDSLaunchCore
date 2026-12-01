# Monocypher 4.0.2 (vendored)

Unmodified copies of these files from the Monocypher 4.0.2 release
(<https://monocypher.org/download/monocypher-4.0.2.tar.gz>, SHA-512
`bf275d4c53ff94af6cdc723a4e002e9f080f4d1436c86c76bb37870b34807f1d7b32331d8ff8a1aeb369e946f3769021e03e63efac25b82efc5abf54dc084714`,
matching the checksum published on the download page):

| File | Release path |
| --- | --- |
| `monocypher.c`, `monocypher.h` | `src/` |
| `monocypher-ed25519.c`, `monocypher-ed25519.h` | `src/optional/` |
| `LICENCE.md` | `LICENCE.md` |

Licence: dual BSD-2-Clause / CC0-1.0 (see `LICENCE.md`); LaunchCore uses it
under BSD-2-Clause. No GPL code.

LaunchCore uses only `crypto_ed25519_check()` (RFC 8032 Ed25519 with SHA-512,
from `monocypher-ed25519.c`) in the bootloader, through
`bootloader/src/ed25519_verify.c`. Monocypher rejects non-canonical signatures
(S >= L) and points that fail to decode, does not branch on secret data, and
was audited by Cure53 (2017). Host tests also use `crypto_ed25519_sign()` and
`crypto_ed25519_key_pair()` to make throwaway signatures. With
`-ffunction-sections -Wl,--gc-sections`, everything else (ChaCha20, Argon2,
X25519, BLAKE2b EdDSA, ...) is discarded by the linker.

To update: replace the five files with those of a newer release, update the
version and checksum above, and run `python3 build.py all` (the RFC 8032 test
vectors in `tests/unit/test_ed25519.c` must still pass).
