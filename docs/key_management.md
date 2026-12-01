# Key Management

**One signing key for the whole team** (the default): one Ed25519 key signs
the bootloaders, images and provisioning blobs of every board (flight
computer, actuator, power, RF, DAQ, gateway, H7). It lives in an **encrypted
key file** committed to each board repository (the same file everywhere);
the **passphrase** is what the team guards. Bootloaders only ever see the
public key.

```
keys/seds-signing.lckey   encrypted signing key + per-vehicle secrets (e2e-<vehicle>)  commit it (same file in every board repo)
keys/seds-signing.pub     public key every bootloader is built with                    commit it
passphrase                team password manager / sealed backups                       never in a repo
```

Per-vehicle secrets (the SEDSnet E2E key of each vehicle) are named secrets in
the same key file, for example `e2e-sweet-v6`, and reach each board through
provisioning, not through the image. A board's flash profile lists
`keys/seds-signing.pub` and picks its vehicle's secret
(`--provision-entry e2e-key=secret:e2e-sweet-v6`).

Why one key: every board trusts the same public key, so one release process
and one passphrase cover the fleet, and the bootloader's key table stays one
entry. The cost is a shared blast radius: a leaked key file *and* passphrase
lets someone sign for every board until the key is rotated. Rotation and
revocation therefore happen for the whole team at once (below). A lost board
does not expose the signing key (boards hold only the public key).

Tools: `tools/launchcore_keys.py` (key files), `tools/launchcore_sign.py`
(signing), `mkimage.py --sign-key`, `mkbundle.py --sign-key`,
`launchcore_flash.py --key-file`. They install their Python packages into a
virtual environment on first use (`tools/launchcore_venv.py`; pinned in
`tools/requirements.txt`).

## Key file format

JSON, version 1 (full description in `tools/launchcore_keyfile.py`):

| Field | Content |
| --- | --- |
| `format`, `version` | `launchcore-keyfile`, `1` |
| `label`, `created` | free text, UTC time |
| `kdf` | `argon2id` (`memory_kib`, `iterations`, `parallelism`, `version` 19) or `scrypt` (`log2_n`, `r`, `p`), and a random 32-byte `salt` |
| `cipher` | `chacha20-poly1305` and a random 12-byte `nonce` |
| `public` | signing algorithm, public key, key id, fingerprint; names of the secrets |
| `ciphertext` | ChaCha20-Poly1305 of `{"signing": {"ed25519_seed"}, "secrets": {...}}` |

The key is `KDF(passphrase, salt, params)`. Every field except `ciphertext`
is canonical-JSON associated data, so changing the label, the public key, a
KDF parameter or the nonce makes decryption fail exactly like a wrong
passphrase does. There is no separate password hash to attack offline: each
guess costs a full KDF run.

KDF defaults: Argon2id, 256 MiB, 3 passes, 4 lanes (about one second on a
laptop). Minimum accepted on creation and on reading: 64 MiB and 2 passes
(scrypt: 2^17 x 8 x 128 bytes = 128 MiB). Argon2id comes from `argon2-cffi`
or, without it, `cryptography`; scrypt (Python's `hashlib`) is used only when
neither provides Argon2id. `rekey --kdf-memory-mib/--kdf-iterations` raises
the cost later.

Passphrase policy (a floor, not a guarantee): at least 5 distinct random words
of 3+ letters (diceware: 5 words are about 65 bits; shorter words such as "in"
or "a" may appear too but don't count), or at least 20 characters
with an estimated 80 bits. Generate it with dice or the password manager,
never by hand.

## Lifecycle

### Generate

On an offline or trusted machine:

```sh
python3 tools/launchcore_keys.py new --key-file keys/seds-signing.lckey \
    --label "SEDS signing 2026-27" --secret e2e-sweet-v6
python3 tools/launchcore_keys.py public --key-file keys/seds-signing.lckey --output keys/seds-signing.pub
git add keys/seds-signing.lckey keys/seds-signing.pub
```

`new` asks for the passphrase twice and never overwrites a file. `public`
asks for the passphrase too: it exports a public key only after
authenticating the file, so an edited `.lckey` cannot slip an attacker's key
into a bootloader. Record the key id and fingerprint (`info`) in the release
notes.

### Build

The bootloader embeds the public key at build time:

```cmake
launchcore_enable_signing(TARGET MyBootloader KEYS ${CMAKE_SOURCE_DIR}/keys/seds-signing.pub)
```

Images are packaged as before and signed once per release, with one
passphrase prompt for all of them:

```sh
python3 tools/launchcore_sign.py image --key-file keys/seds-signing.lckey \
    build/app.slotA.launchcore.img build/app.slotB.launchcore.img
python3 tools/mkbundle.py --bootloader build/Bootloader.bin --bootloader-version 4 \
    --sign-key keys/seds-signing.lckey --output build/boot.lcbundle
python3 tools/launchcore_sign.py verify --pub keys/seds-signing.pub build/*.img build/*.lcbundle
```

### Passphrase handling for many people, offline

- One passphrase per key file, stored in the team password manager (offline
  vault export for the field) and on paper in a sealed envelope with the
  faculty advisor. Two or three people who sign releases know it.
- Signing needs the repository and the passphrase, nothing else: no network,
  no hardware token. A launch-site laptop without Internet works once its
  LaunchCore venv exists (create it before travelling).
- People leaving the team: `rekey` to a new passphrase, commit, retire the
  old one. The signing key is unchanged; if the person could have copied the
  decrypted key (they ran signing on their own machine while it was
  compromised, or they are no longer trusted), rotate the key instead.

Scripted builds (CI, a build server) may give the passphrase without a
terminal. In order of preference:

| Method | Risk |
| --- | --- |
| `--passphrase-fd N` / `LAUNCHCORE_KEY_PASSPHRASE_FD` | best: a pipe from the secret store, never on disk or in the environment |
| `--passphrase-file F` / `LAUNCHCORE_KEY_PASSPHRASE_FILE` (mode 600 enforced) | the file is a copy of the passphrase on disk; delete it after use |
| `LAUNCHCORE_KEY_PASSPHRASE` | visible to every process of the user (`/proc/<pid>/environ`), inherited by children, easily logged; avoid |

Decrypted keys exist only in the signing process's memory and are
overwritten when it finishes (best effort in Python). No tool writes a
private key or a secret to disk, prints it, or puts it in a build directory;
the only exception is `export-secret`, an explicit command that writes one
named secret (never the signing key) in plaintext for a host that needs it,
such as the ground station's copy of the E2E key.

### Rotation

Rotate the team key when it may have leaked, when someone who held the
decrypted key leaves, and otherwise once per season. A board that left your
control is a reason to rotate its vehicle's *provisioned secrets* (at RDP
level 0 they are readable), not the signing key, which is not on the board.
Because one key covers all boards, a rotation is a fleet-wide release: every
board repository gets the new `.lckey`/`.pub`, every bootloader is rebuilt.

The running bootloader verifies against the keys built into **itself**, so a
new key reaches a board inside a new bootloader:

1. `launchcore_keys.py new --key-file keys/seds-signing-2027.lckey` and export its
   `.pub`.
2. Build the new bootloader with **both** keys during the changeover, newest
   first, and a higher `LAUNCHCORE_BOOTLOADER_VERSION`:
   `launchcore_enable_signing(TARGET bl KEYS keys/seds-signing-2027.pub keys/seds-signing.pub)`.
3. Make the **transition bundle**: the new bootloader, signed with the
   **old** key, which is what the running bootloaders trust:
   `mkbundle.py --bootloader build/Bootloader.bin --bootloader-version 5 --sign-key keys/seds-signing.lckey --output transition.lcbundle`.
4. Install it (bootloader OTA or recovery). The board now trusts both keys.
5. Sign new images with the new key. When every board runs the transition
   bootloader, build one with only the new key, sign its bundle with the new
   key, install it everywhere. The old key is now revoked on every board.
6. Re-provision with a higher sequence if provisioned secrets change.

On the bench, a wired flash of the new bootloader (`launchcore_flash.py
--stage bootloader`) does the same in one step.

### Revocation

Revocation is rotation: a key is revoked on a board when the board runs a
bootloader that no longer lists it. Images and bundles signed with the
revoked key are refused from then on, including at boot (with
`LAUNCHCORE_VERIFY_AT_BOOT`), so re-sign the current application with the new
key *before* installing the revoking bootloader, or the board falls back to
recovery.

Revocation is also the only rollback protection: LaunchCore allows installing
any older image signed by a trusted key (no minimum-version counter). When a
release must never run again, rotate the key, re-sign the releases that may
still run, and revoke the old key.

### Lost or stolen board

1. Assume its **provisioned secrets** are compromised if it was at RDP level
   0 (they are readable over SWD); at RDP level 1 or 2 they are protected
   unless the attacker can glitch the MCU.
2. Rotate those secrets: a new E2E key for the vehicle
   (`add-secret --name e2e-sweet-v6-2027`), re-provision every other board with it and
   a higher sequence, update the ground station.
3. The **signing key does not need rotating** because of a lost board: the
   board holds only the public key. Rotate it only if the key file and its
   passphrase may have leaked together.

### Lost passphrase or key file

Without the passphrase the key is gone. Boards keep running and accept
nothing new except over SWD: flash a bootloader with a new key over the wired
path (`launchcore_flash.py --stage all`). At RDP level 2 there is no wired
path; this is the main reason RDP 2 needs an explicit per-board decision and
two people who know the passphrase.

## Commands

| Command | Does |
| --- | --- |
| `launchcore_keys.py new --key-file F [--secret NAME]...` | new signing key (and random 32-byte secrets) in a new encrypted file |
| `launchcore_keys.py info --key-file F [--verify]` | label, KDF, key id, fingerprints; `--verify` authenticates with the passphrase |
| `launchcore_keys.py public --key-file F --output X.pub` | export the public key (authenticated) |
| `launchcore_keys.py check-pub --key-file F --pub X.pub` | does a committed `.pub` belong to this key file |
| `launchcore_keys.py rekey --key-file F` | new passphrase, fresh salt and nonce (and optionally a new KDF cost) |
| `launchcore_keys.py add-secret --key-file F --name N [--from-file hex]` | add a named secret |
| `launchcore_keys.py export-secret --key-file F --name N --output P` | write one secret in plaintext (mode 600) for a host that needs it |
| `launchcore_sign.py image/bundle --key-file F FILE...` | sign in place (or `--output`/`--suffix`) |
| `launchcore_sign.py verify --pub X.pub FILE...` | check signatures, no passphrase |
| `launchcore_sign.py provision --key-file F --sequence N --entry ...` | build a provisioning blob offline |
