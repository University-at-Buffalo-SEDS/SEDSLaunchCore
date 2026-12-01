#!/usr/bin/env python3
"""Create and manage passphrase-encrypted LaunchCore key files (*.lckey).

    launchcore_keys.py new    --key-file keys/seds-signing.lckey --label "SEDS signing 2026-27" [--secret e2e]
    launchcore_keys.py public --key-file keys/seds-signing.lckey [--output keys/seds-signing.pub | -]
    launchcore_keys.py info   --key-file keys/seds-signing.lckey [--verify]
    launchcore_keys.py rekey  --key-file keys/seds-signing.lckey
    launchcore_keys.py add-secret --key-file keys/seds-signing.lckey --name e2e [--from-file e2e.key]
    launchcore_keys.py export-secret --key-file keys/seds-signing.lckey --name e2e --output ~/gs/e2e.key
    launchcore_keys.py remember --key-file keys/seds-signing.lckey
    launchcore_keys.py forget   --key-file keys/seds-signing.lckey

The key file is encrypted with a key derived from the passphrase (Argon2id,
~256 MiB, ~1 s) and is safe to commit; the passphrase is not. The passphrase
comes from, in order: --passphrase-fd / --passphrase-file /
$LAUNCHCORE_KEY_PASSPHRASE_FD / $LAUNCHCORE_KEY_PASSPHRASE_FILE /
$LAUNCHCORE_KEY_PASSPHRASE; the OS password store (macOS Keychain, Windows
Credential Manager, Linux Secret Service) once `remember` has put it there,
unless --no-keyring or LAUNCHCORE_NO_KEYRING=1; the terminal prompt. Only
`remember` on a personal machine: anyone using your unlocked login session
can then sign. When a passphrase typed at the prompt works and nothing is
stored for that key yet, the tools offer to save it ([y/N/never]); "never" is
remembered per key in a small non-secret preferences file.
See docs/key_management.md for the risks of each source.

`new` also writes the public key next to the key file (<name>.pub), and
`public` writes there by default (`--output -` prints it instead). A .pub
that holds a different key is never replaced without --force.
No command prints key material; info shows ids and fingerprints only.
"""

from __future__ import annotations

import argparse
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import launchcore_venv  # noqa: E402

# Commands that read the passphrase (and so may use or offer the OS password store).
PASSPHRASE_COMMANDS = ("new", "info", "public", "check-pub", "rekey", "add-secret", "export-secret")


def _source(args, keyfile):
    return keyfile.PassphraseSource(fd=args.passphrase_fd, file=args.passphrase_file)


def _store(args):
    import launchcore_keystore as keystore
    return keystore.store_for(getattr(args, "no_keyring", False))


def _unlock(args, keyfile, what=None):
    import launchcore_keystore as keystore
    return keystore.unlock(args.key_file, _source(args, keyfile), _store(args), what=what)


def _needs_keyring(args) -> bool:
    """Whether this run may talk to the OS password store (so the venv
    bootstrap must provide the keyring package)."""
    import launchcore_keystore as keystore
    if args.command in ("remember", "forget"):
        return True
    if args.command not in PASSPHRASE_COMMANDS or keystore.disabled(args.no_keyring):
        return False
    if args.command in ("info", "rekey"):
        return True  # info reports whether a passphrase is stored; rekey updates it
    return not keystore.has_explicit_passphrase(args.passphrase_fd, args.passphrase_file)


def default_pub_path(key_file: Path) -> Path:
    """<stem>.pub next to the key file."""
    return key_file.with_suffix(".pub")


def _existing_pub(keyfile, path: Path):
    """(public key bytes or None, fingerprint text) of an existing .pub."""
    try:
        public = keyfile.parse_public_key_text(path.read_text(encoding="utf-8"))
    except (keyfile.KeyFileError, OSError, UnicodeDecodeError, ValueError):
        return None, "unreadable"
    return public, keyfile.fingerprint(public)


def _refuse_different_pub(keyfile, path: Path, new_fingerprint: str) -> None:
    _, old = _existing_pub(keyfile, path)
    raise keyfile.KeyFileError(f"{path} already exists and holds a different public key (fingerprint {old}; "
                               f"this key file's is {new_fingerprint}); refusing to replace it without --force")


def write_pub(keyfile, document: dict, output: Path, force: bool = False) -> str:
    """Write the .pub; returns 'wrote', 'updated' or 'unchanged'."""
    text = keyfile.public_key_text(document)
    signing = document["public"]["signing"]
    status = "wrote"
    if output.exists():
        public, _ = _existing_pub(keyfile, output)
        if public is not None and public.hex() == signing["public_key"]:
            if output.read_text(encoding="utf-8") == text:
                return "unchanged"
            status = "updated"
        elif not force:
            _refuse_different_pub(keyfile, output, signing["fingerprint"])
        else:
            status = "replaced"
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(text, encoding="utf-8")
    return status


def _maybe_offer(args, keyfile, document: dict, passphrase: str, typed: bool) -> None:
    """After a passphrase was typed on a terminal: offer to save it."""
    import launchcore_keystore as keystore
    if not typed or not sys.stdin.isatty():
        return
    store = keystore.store_for(getattr(args, "no_keyring", False))
    if store is not None and not store.available:
        store.note_unavailable()
        return
    keystore.offer_to_remember(store, document, passphrase)


def cmd_new(args, keyfile) -> int:
    path = args.key_file
    if path.exists():
        raise keyfile.KeyFileError(f"{path} already exists; refusing to overwrite a key file")
    if path.suffix != keyfile.SUFFIX:
        raise keyfile.KeyFileError(f"key files end in {keyfile.SUFFIX}")
    pub = default_pub_path(path)
    if pub.exists() and not args.force:
        # Checked before generating anything: a new key always differs.
        _refuse_different_pub(keyfile, pub, "(new key)")
    kdf = keyfile.new_kdf(args.kdf, args.kdf_memory_mib, args.kdf_iterations)
    source = _source(args, keyfile)
    passphrase = keyfile.read_new_passphrase(source)
    document = keyfile.create(path, passphrase, args.label or "", tuple(args.secret or ()), kdf)
    signing = document["public"]["signing"]
    print(f"wrote {path} (encrypted, {kdf['name']})")
    print(f"  signing key id {signing['key_id']}  fingerprint {signing['fingerprint']}")
    for name in document["public"]["secrets"]:
        print(f"  secret {name!r} (32 random bytes)")
    status = write_pub(keyfile, document, pub, force=args.force)
    print(f"{status} {pub} (public key: commit it; copy it to each board's keys/ directory)")
    print("Store the passphrase in the team password manager; without it the key file is useless.")
    _maybe_offer(args, keyfile, document, passphrase, source.is_interactive())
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
    print(f"  passphrase in OS password store: {_stored_status(args, document)}")
    if not args.verify:
        print(f"  secrets: {', '.join(document['public']['secrets']) or 'none'}")
        print("  (public data not yet authenticated: use --verify to check it with the passphrase)")
        return 0
    with _unlock(args, keyfile).keys as keys:
        print("  passphrase OK; the file is authentic and the public key matches the private key")
        for name in keys.secret_names():
            print(f"  secret {name!r}: fingerprint {keyfile.secret_fingerprint(name, keys.secret(name))}")
    return 0


def _stored_status(args, document) -> str:
    """yes / no / why it is unknown; never the passphrase itself."""
    import launchcore_keystore as keystore
    store = keystore.store_for(args.no_keyring)
    if store is None:
        return "not checked (--no-keyring / LAUNCHCORE_NO_KEYRING)"
    present = store.contains(keystore.account(document))
    if present is None:
        return f"unknown ({store.reason})"
    return f"{'yes' if present else 'no'} ({store.name})"


def cmd_public(args, keyfile) -> int:
    if args.output not in (None, "-") and not args.output.endswith(".pub") and not args.force_name:
        raise keyfile.KeyFileError(f"--output {args.output!r} does not end in .pub (typo?); omit --output to "
                                   f"write {default_pub_path(args.key_file)}, or pass --force-name")
    document = keyfile.load_document(args.key_file)
    if not args.no_verify:
        # Never export a public key that has not been authenticated: an edited
        # key file could otherwise put an attacker's key into a bootloader.
        with _unlock(args, keyfile).keys:
            pass
    if args.output == "-":
        sys.stdout.write(keyfile.public_key_text(document))
        return 0
    output = Path(args.output) if args.output else default_pub_path(args.key_file)
    status = write_pub(keyfile, document, output, force=args.force)
    print(f"{status} {output} (key id {document['public']['signing']['key_id']}, "
          f"fingerprint {document['public']['signing']['fingerprint']})")
    return 0


def cmd_check_pub(args, keyfile) -> int:
    with _unlock(args, keyfile).keys as keys:
        public = keyfile.parse_public_key_text(args.pub.read_text())
        if public != keys.public_key:
            print(f"{args.pub} does NOT match {args.key_file}", file=sys.stderr)
            return 1
    print(f"{args.pub} matches {args.key_file}")
    return 0


def cmd_rekey(args, keyfile) -> int:
    import launchcore_keystore as keystore
    store = _store(args)
    unlocked = keystore.unlock(args.key_file, _source(args, keyfile), store,
                               what=f"Current passphrase for {args.key_file.name}", offer=False)
    unlocked.keys.wipe()
    old, name = unlocked.passphrase, unlocked.account
    # The new passphrase comes from --new-passphrase-fd/-file, else the terminal
    # (never from the environment variables that may hold the old one).
    new_source = keyfile.PassphraseSource(fd=args.new_passphrase_fd, file=args.new_passphrase_file, env={})
    new = keyfile.read_new_passphrase(new_source)
    kdf = None
    if args.kdf or args.kdf_memory_mib or args.kdf_iterations:
        kdf = keyfile.new_kdf(args.kdf, args.kdf_memory_mib, args.kdf_iterations)
    document = keyfile.rekey(args.key_file, old, new, kdf)
    print(f"re-encrypted {args.key_file} under the new passphrase (new salt and nonce); the signing key "
          "is unchanged. Commit the file and retire the old passphrase.")
    # The signing key (and so the store account) is unchanged: keep an entry
    # that exists in step with the file; never create one unasked.
    if store is None:
        print("OS password store not checked (--no-keyring): if it holds the old passphrase, run "
              "`launchcore_keys.py remember` (or `forget`).")
    else:
        present = store.contains(name)
        if present:
            store.set(name, new)
            print(f"updated the passphrase stored in {store.name}")
        elif present is None:
            print(f"could not check the OS password store ({store.reason}); if it holds the old passphrase, "
                  "run `launchcore_keys.py remember` there.")
        elif new_source.is_interactive() and sys.stdin.isatty():
            keystore.offer_to_remember(store, document, new)
    print("Other machines that remembered the old passphrase will say so and ask; answer y to update them.")
    return 0


def cmd_add_secret(args, keyfile) -> int:
    unlocked = _unlock(args, keyfile)
    unlocked.keys.wipe()
    passphrase = unlocked.passphrase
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
    with _unlock(args, keyfile).keys as keys:
        value = keys.secret(args.name)
        fd = os.open(args.output, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as handle:
            handle.write(value.hex() + "\n")
    print(f"wrote secret {args.name!r} to {args.output} (mode 600, PLAINTEXT). It is for a host that needs "
          "it (e.g. the ground station); keep it off shared disks and out of every repository.")
    return 0


def cmd_remember(args, keyfile) -> int:
    import launchcore_keystore as keystore
    store = keystore.PasswordStore()
    if not store.available:
        raise keyfile.KeyFileError(f"cannot remember the passphrase: {store.reason}")
    document = keyfile.load_document(args.key_file)
    passphrase = _source(args, keyfile).read(f"Passphrase for {args.key_file.name}")
    # Only a passphrase that opens the file is stored, under the account of
    # the now-authenticated signing key.
    with keyfile.decrypt(document, passphrase):
        pass
    name = keystore.account(document)
    replaced = store.contains(name)
    store.set(name, passphrase)
    keystore.Preferences().set_never(name, False)  # an explicit remember undoes "never"
    print(f"{'replaced' if replaced else 'stored'} the passphrase for key id "
          f"{document['public']['signing']['key_id']} in {store.name} "
          f"(service {keystore.SERVICE!r}, account {name!r}).")
    print("The key tools now use it without asking. Anyone using this unlocked login session can sign with "
          "it; remove it with `launchcore_keys.py forget --key-file " + str(args.key_file) + "`.")
    return 0


def cmd_forget(args, keyfile) -> int:
    import launchcore_keystore as keystore
    store = keystore.PasswordStore()
    document = keyfile.load_document(args.key_file)
    key_id = document["public"]["signing"]["key_id"]
    if store.delete(keystore.account(document)):
        print(f"removed the stored passphrase for key id {key_id} from {store.name}")
    else:
        print(f"no passphrase for key id {key_id} is stored in {store.name}")
    return 0


def make_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                     epilog=__doc__.split("\n\n", 1)[1],
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    def common(p, passphrase=True, keyring=True):
        p.add_argument("--key-file", required=True, type=Path, help="the .lckey file")
        if passphrase:
            p.add_argument("--passphrase-fd", type=int, help="read the passphrase from this file descriptor")
            p.add_argument("--passphrase-file", type=Path, help="read the passphrase from this file (mode 600)")
        if keyring:
            p.add_argument("--no-keyring", action="store_true",
                           help="do not use a passphrase stored in the OS password store (also "
                                "LAUNCHCORE_NO_KEYRING=1)")

    def kdf_options(p):
        p.add_argument("--kdf", choices=("argon2id", "scrypt"), help="default: argon2id when available")
        p.add_argument("--kdf-memory-mib", type=int, help="KDF memory (default 256, minimum 64 for Argon2id)")
        p.add_argument("--kdf-iterations", type=int, help="Argon2id passes (default 3, minimum 2)")

    p = sub.add_parser("new", help="generate a signing key (and secrets) into a new encrypted key file, and "
                                   "its .pub next to it")
    common(p)
    p.add_argument("--force", action="store_true", help="replace an existing <name>.pub holding another key")
    kdf_options(p)
    p.add_argument("--label", help="free text stored in the file (e.g. vehicle and season)")
    p.add_argument("--secret", action="append", metavar="NAME",
                   help="also generate a random 32-byte secret NAME (e.g. e2e); repeatable")
    p.set_defaults(func=cmd_new)

    p = sub.add_parser("info", help="show ids, fingerprints and whether the OS password store holds the "
                                    "passphrase (yes/no; no key material)")
    common(p)
    p.add_argument("--verify", action="store_true", help="ask for the passphrase and authenticate the file")
    p.set_defaults(func=cmd_info)

    p = sub.add_parser("public", help="export the signing public key (.pub) for the bootloader build")
    common(p)
    p.add_argument("--output", help="write the .pub here (default: <key file name>.pub next to the key "
                                    "file; '-' prints it)")
    p.add_argument("--force", action="store_true", help="replace an existing .pub that holds a different key")
    p.add_argument("--force-name", action="store_true", help="allow an --output that does not end in .pub")
    p.add_argument("--no-verify", action="store_true",
                   help="skip the passphrase check (exports UNAUTHENTICATED public data)")
    p.set_defaults(func=cmd_public)

    p = sub.add_parser("check-pub", help="check that a committed .pub belongs to the key file")
    common(p)
    p.add_argument("--pub", required=True, type=Path)
    p.set_defaults(func=cmd_check_pub)

    p = sub.add_parser("rekey", help="change the passphrase (and optionally the KDF parameters); updates "
                                     "the OS password store entry if there is one")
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

    p = sub.add_parser("remember", help="check the passphrase, then keep it in the OS password store "
                                        "(personal machines only; see docs/key_management.md)")
    common(p, keyring=False)
    p.set_defaults(func=cmd_remember)

    p = sub.add_parser("forget", help="remove this key file's passphrase from the OS password store")
    common(p, passphrase=False, keyring=False)
    p.set_defaults(func=cmd_forget)
    return parser


def main(argv=None) -> int:
    args = make_parser().parse_args(argv)
    try:
        launchcore_venv.ensure(["cryptography"] + (["keyring"] if _needs_keyring(args) else []), __file__, argv)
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
