#!/usr/bin/env python3
"""Create and manage passphrase-encrypted LaunchCore key files (*.lckey).

    launchcore_keys.py new    --key-file keys/seds-signing.lckey --label "SEDS signing 2026-27" [--secret e2e]
    launchcore_keys.py public --key-file keys/seds-signing.lckey --output keys/seds-signing.pub
    launchcore_keys.py info   --key-file keys/seds-signing.lckey [--verify]
    launchcore_keys.py rekey  --key-file keys/seds-signing.lckey
    launchcore_keys.py add-secret --key-file keys/seds-signing.lckey --name e2e [--from-file e2e.key]
    launchcore_keys.py export-secret --key-file keys/seds-signing.lckey --name e2e --output ~/gs/e2e.key

The key file is encrypted with a key derived from the passphrase (Argon2id,
~256 MiB, ~1 s) and is safe to commit; the passphrase is not. Passphrases are
read from the terminal, or for scripted use from --passphrase-fd /
--passphrase-file / $LAUNCHCORE_KEY_PASSPHRASE_FD / $LAUNCHCORE_KEY_PASSPHRASE_FILE
/ $LAUNCHCORE_KEY_PASSPHRASE (see docs/key_management.md for the risks).
No command prints key material; info shows ids and fingerprints only.
"""

from __future__ import annotations

import argparse
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import launchcore_venv  # noqa: E402


def _source(args, keyfile):
    return keyfile.PassphraseSource(fd=args.passphrase_fd, file=args.passphrase_file)


def cmd_new(args, keyfile) -> int:
    path = args.key_file
    if path.exists():
        raise keyfile.KeyFileError(f"{path} already exists; refusing to overwrite a key file")
    if path.suffix != keyfile.SUFFIX:
        raise keyfile.KeyFileError(f"key files end in {keyfile.SUFFIX}")
    kdf = keyfile.new_kdf(args.kdf, args.kdf_memory_mib, args.kdf_iterations)
    passphrase = keyfile.read_new_passphrase(_source(args, keyfile))
    document = keyfile.create(path, passphrase, args.label or "", tuple(args.secret or ()), kdf)
    signing = document["public"]["signing"]
    print(f"wrote {path} (encrypted, {kdf['name']})")
    print(f"  signing key id {signing['key_id']}  fingerprint {signing['fingerprint']}")
    for name in document["public"]["secrets"]:
        print(f"  secret {name!r} (32 random bytes)")
    print("Next: launchcore_keys.py public --key-file", path, "--output <board>/keys/<name>.pub")
    print("Store the passphrase in the team password manager; without it the key file is useless.")
    return 0


def cmd_info(args, keyfile) -> int:
    document = keyfile.load_document(args.key_file)
    signing = document["public"]["signing"]
    kdf = document["kdf"]
    params = ", ".join(f"{k}={v}" for k, v in sorted(kdf.items()) if k not in ("name", "salt"))
    print(f"{args.key_file}: LaunchCore key file v{document['version']}, label {document.get('label')!r}, "
          f"created {document.get('created')}")
    print(f"  kdf {kdf['name']} ({params}), cipher {document['cipher']['name']}")
    print(f"  signing key ed25519, key id {signing['key_id']}, fingerprint {signing['fingerprint']}")
    if not args.verify:
        print(f"  secrets: {', '.join(document['public']['secrets']) or 'none'}")
        print("  (public data not yet authenticated: use --verify to check it with the passphrase)")
        return 0
    with keyfile.decrypt(document, _source(args, keyfile).read(f"Passphrase for {args.key_file.name}")) as keys:
        print("  passphrase OK; the file is authentic and the public key matches the private key")
        for name in keys.secret_names():
            print(f"  secret {name!r}: fingerprint {keyfile.secret_fingerprint(name, keys.secret(name))}")
    return 0


def cmd_public(args, keyfile) -> int:
    document = keyfile.load_document(args.key_file)
    if not args.no_verify:
        # Never export a public key that has not been authenticated: an edited
        # key file could otherwise put an attacker's key into a bootloader.
        with keyfile.decrypt(document, _source(args, keyfile).read(f"Passphrase for {args.key_file.name}")):
            pass
    text = keyfile.public_key_text(document)
    if args.output is None:
        sys.stdout.write(text)
    else:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text)
        print(f"wrote {args.output} (key id {document['public']['signing']['key_id']})")
    return 0


def cmd_check_pub(args, keyfile) -> int:
    document = keyfile.load_document(args.key_file)
    with keyfile.decrypt(document, _source(args, keyfile).read(f"Passphrase for {args.key_file.name}")) as keys:
        public = keyfile.parse_public_key_text(args.pub.read_text())
        if public != keys.public_key:
            print(f"{args.pub} does NOT match {args.key_file}", file=sys.stderr)
            return 1
    print(f"{args.pub} matches {args.key_file}")
    return 0


def cmd_rekey(args, keyfile) -> int:
    source = _source(args, keyfile)
    old = source.read(f"Current passphrase for {args.key_file.name}")
    # The new passphrase comes from --new-passphrase-fd/-file, else the terminal
    # (never from the environment variables that may hold the old one).
    new_source = keyfile.PassphraseSource(fd=args.new_passphrase_fd, file=args.new_passphrase_file, env={})
    new = keyfile.read_new_passphrase(new_source)
    kdf = None
    if args.kdf or args.kdf_memory_mib or args.kdf_iterations:
        kdf = keyfile.new_kdf(args.kdf, args.kdf_memory_mib, args.kdf_iterations)
    keyfile.rekey(args.key_file, old, new, kdf)
    print(f"re-encrypted {args.key_file} under the new passphrase (new salt and nonce); the signing key "
          "is unchanged. Commit the file and retire the old passphrase.")
    return 0


def cmd_add_secret(args, keyfile) -> int:
    source = _source(args, keyfile)
    passphrase = source.read(f"Passphrase for {args.key_file.name}")
    if args.from_file is not None:
        text = args.from_file.read_text().strip()
        try:
            value = bytes.fromhex(text.removeprefix("0x"))
        except ValueError as error:
            raise keyfile.KeyFileError(f"{args.from_file} must hold 64 hex digits") from error
    else:
        import secrets
        value = secrets.token_bytes(keyfile.SECRET_BYTES)
    keyfile.rekey(args.key_file, passphrase, passphrase, add_secrets={args.name: value}, check_passphrase=False)
    print(f"added secret {args.name!r} to {args.key_file}")
    return 0


def cmd_export_secret(args, keyfile) -> int:
    if args.output.exists():
        raise keyfile.KeyFileError(f"{args.output} exists; refusing to overwrite")
    with keyfile.open_keys(args.key_file, _source(args, keyfile)) as keys:
        value = keys.secret(args.name)
        fd = os.open(args.output, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as handle:
            handle.write(value.hex() + "\n")
    print(f"wrote secret {args.name!r} to {args.output} (mode 600, PLAINTEXT). It is for a host that needs "
          "it (e.g. the ground station); keep it off shared disks and out of every repository.")
    return 0


def make_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)

    def common(p, passphrase=True):
        p.add_argument("--key-file", required=True, type=Path, help="the .lckey file")
        if passphrase:
            p.add_argument("--passphrase-fd", type=int, help="read the passphrase from this file descriptor")
            p.add_argument("--passphrase-file", type=Path, help="read the passphrase from this file (mode 600)")

    def kdf_options(p):
        p.add_argument("--kdf", choices=("argon2id", "scrypt"), help="default: argon2id when available")
        p.add_argument("--kdf-memory-mib", type=int, help="KDF memory (default 256, minimum 64 for Argon2id)")
        p.add_argument("--kdf-iterations", type=int, help="Argon2id passes (default 3, minimum 2)")

    p = sub.add_parser("new", help="generate a signing key (and secrets) into a new encrypted key file")
    common(p)
    kdf_options(p)
    p.add_argument("--label", help="free text stored in the file (e.g. vehicle and season)")
    p.add_argument("--secret", action="append", metavar="NAME",
                   help="also generate a random 32-byte secret NAME (e.g. e2e); repeatable")
    p.set_defaults(func=cmd_new)

    p = sub.add_parser("info", help="show ids and fingerprints (no key material)")
    common(p)
    p.add_argument("--verify", action="store_true", help="ask for the passphrase and authenticate the file")
    p.set_defaults(func=cmd_info)

    p = sub.add_parser("public", help="export the signing public key (.pub) for the bootloader build")
    common(p)
    p.add_argument("--output", type=Path, help="write the .pub here (default: stdout)")
    p.add_argument("--no-verify", action="store_true",
                   help="skip the passphrase check (exports UNAUTHENTICATED public data)")
    p.set_defaults(func=cmd_public)

    p = sub.add_parser("check-pub", help="check that a committed .pub belongs to the key file")
    common(p)
    p.add_argument("--pub", required=True, type=Path)
    p.set_defaults(func=cmd_check_pub)

    p = sub.add_parser("rekey", help="change the passphrase (and optionally the KDF parameters)")
    common(p)
    kdf_options(p)
    p.add_argument("--new-passphrase-fd", type=int)
    p.add_argument("--new-passphrase-file", type=Path)
    p.set_defaults(func=cmd_rekey)

    p = sub.add_parser("add-secret", help="add a named 32-byte secret (random, or from a hex file)")
    common(p)
    p.add_argument("--name", required=True)
    p.add_argument("--from-file", type=Path, help="64 hex digits (e.g. an existing E2E key)")
    p.set_defaults(func=cmd_add_secret)

    p = sub.add_parser("export-secret", help="write one named secret in PLAINTEXT for a host that needs it")
    common(p)
    p.add_argument("--name", required=True)
    p.add_argument("--output", required=True, type=Path)
    p.set_defaults(func=cmd_export_secret)
    return parser


def main(argv=None) -> int:
    args = make_parser().parse_args(argv)
    try:
        launchcore_venv.ensure(["cryptography"], __file__, argv)
    except launchcore_venv.BootstrapError as error:
        print(f"launchcore_keys: {error}", file=sys.stderr)
        return 2
    import launchcore_keyfile as keyfile
    try:
        return args.func(args, keyfile)
    except keyfile.KeyFileError as error:
        print(f"launchcore_keys: {error}", file=sys.stderr)
        return 1
    except OSError as error:
        print(f"launchcore_keys: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
