# TweetNaCl 20140427 (vendored)

Unmodified `tweetnacl.c` and `tweetnacl.h` from
<https://tweetnacl.cr.yp.to/20140427/> (Bernstein, van Gastel, Janssen,
Lange, Schwabe, Smetsers), public domain:

| File | SHA-256 |
| --- | --- |
| `tweetnacl.c` | `02e65bc3013ff2168983365e55906bc783c4c7e0a60d8100f17bb303a17175c4` |
| `tweetnacl.h` | `43f29ad721d9927b747b0100ab4160c119e7bb180c7c98a66e4bf79d31244287` |

LaunchCore's compact Ed25519 backend (`bootloader/src/ed25519_compact.c`,
`LAUNCHCORE_ED25519_BACKEND=compact`) includes `tweetnacl.c` and uses only its
Ed25519 group arithmetic and SHA-512 compression (`unpackneg`, `scalarmult`,
`scalarbase`, `add`, `pack`, `reduce`, `crypto_hashblocks`). It adds the
checks TweetNaCl's `crypto_sign_open` lacks (S < L) and hashes the message in
a stream instead of copying it. Everything else is discarded by
`--gc-sections`. It is about 3x smaller and about 15-20x slower than the
default Monocypher backend; see `docs/security_model.md`.
