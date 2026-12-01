#!/usr/bin/env python3
"""Sign LaunchCore images, bootloader bundles and provisioning blobs with the
Ed25519 key in an encrypted key file, asking for the passphrase once.

    launchcore_sign.py image  --key-file keys/seds-signing.lckey build/app.slotA.img build/app.slotB.img
    launchcore_sign.py bundle --key-file keys/seds-signing.lckey build/boot.lcbundle
    launchcore_sign.py verify --pub keys/seds-signing.pub build/app.slotA.img build/boot.lcbundle
    launchcore_sign.py provision --key-file keys/seds-signing.lckey --sequence 3 \\
        --entry device-name=str:h7-001 --entry e2e-key=secret:e2e --output build/h7-001.lcprov

Files are signed in place unless --output (single input) or --suffix is given.
The private key is decrypted in memory only and never written anywhere.
The passphrase comes from --passphrase-fd/--passphrase-file or the
LAUNCHCORE_KEY_PASSPHRASE* variables, else from the OS password store when
`launchcore_keys.py remember` put it there (not with --no-keyring), else from
the terminal; a passphrase typed there can be saved in the store when asked
([y/N/never]).
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import launchcore_venv  # noqa: E402
import launchcore_signing as signing  # noqa: E402


def _outputs(args) -> list[tuple[Path, Path]]:
    if args.output is not None and len(args.files) != 1:
        raise signing.SigningError("--output takes exactly one input file")
    pairs = []
    for path in args.files:
        if args.output is not None:
            out = args.output
        elif args.suffix:
            out = path.with_name(path.name + args.suffix)
        else:
            out = path
        pairs.append((path, out))
    return pairs


def _keys(args, keyfile):
    import launchcore_keystore as keystore
    source = keyfile.PassphraseSource(fd=args.passphrase_fd, file=args.passphrase_file)
    return keystore.open_keys(args.key_file, source, keystore.store_for(args.no_keyring))


def _needs_keyring(args) -> bool:
    import launchcore_keystore as keystore
    if getattr(args, "key_file", None) is None or getattr(args, "no_sign", False):
        return False
    return not (keystore.disabled(args.no_keyring)
                or keystore.has_explicit_passphrase(args.passphrase_fd, args.passphrase_file))


def cmd_image(args, keyfile) -> int:
    pairs = _outputs(args)
    inputs = {path: path.read_bytes() for path, _ in pairs}
    for path, data in inputs.items():  # refuse bad inputs before asking for the passphrase
        signing.parse_image(data)
    with _keys(args, keyfile) as keys:
        for path, out in pairs:
            signed = signing.sign_image(inputs[path], keys, resign=args.resign)
            out.write_bytes(signed)
            print(f"signed {out} (key id 0x{keys.key_id:08x})")
    return 0


def cmd_bundle(args, keyfile) -> int:
    pairs = _outputs(args)
    inputs = {path: path.read_bytes() for path, _ in pairs}
    for path, data in inputs.items():
        header, _ = signing.parse_bundle(data)
        if header["app_size"]:
            app = data[header["app_offset"]:header["app_offset"] + header["app_size"]]
            if not signing.parse_image(app).signed:
                raise signing.SigningError(f"{path}: the bundled application image is unsigned; sign it "
                                           "before mkbundle.py")
    with _keys(args, keyfile) as keys:
        for path, out in pairs:
            out.write_bytes(signing.sign_bundle(inputs[path], keys, resign=args.resign))
            print(f"signed bootloader in {out} (key id 0x{keys.key_id:08x})")
    return 0


def load_public_keys(paths) -> list[bytes]:
    import launchcore_keyfile as keyfile
    return [keyfile.parse_public_key_text(Path(p).read_text()) for p in paths]


def cmd_verify(args, keyfile) -> int:
    public = load_public_keys(args.pub)
    failures = 0
    for path in args.files:
        data = path.read_bytes()
        kind = "bundle" if data[:4] == signing.BUNDLE_MAGIC.to_bytes(4, "little") else "image"
        try:
            ok = signing.verify_bundle(data, public) if kind == "bundle" else signing.verify_image(data, public)
            detail = "" if kind == "bundle" else f" ({signing.parse_image(data).describe()})"
        except signing.SigningError as error:
            ok, detail = False, f" ({error})"
        print(f"{path}: {kind} signature {'valid' if ok else 'INVALID'}{detail}")
        failures += not ok
    return 1 if failures else 0


def parse_entry(text: str, keys=None) -> tuple[int, bytes]:
    """TAG=KIND:VALUE with KIND str (UTF-8), hex, u32, file (raw bytes) or
    secret (a named secret from the key file)."""
    if "=" not in text or ":" not in text.split("=", 1)[1]:
        raise signing.SigningError(f"--entry {text!r}: expected TAG=KIND:VALUE")
    tag, rest = text.split("=", 1)
    kind, value = rest.split(":", 1)
    if kind == "str":
        data = value.encode("utf-8")
    elif kind == "hex":
        data = bytes.fromhex(value)
    elif kind == "u32":
        data = int(value, 0).to_bytes(4, "little")
    elif kind == "file":
        data = Path(value).read_bytes()
    elif kind == "secret":
        if keys is None:
            raise signing.SigningError("secret: entries need the key file")
        data = keys.secret(value)
    else:
        raise signing.SigningError(f"--entry {text!r}: unknown kind {kind!r}")
    return signing.parse_tag(tag), data


def cmd_provision(args, keyfile) -> int:
    uid = bytes.fromhex(args.device_uid).ljust(16, b"\0") if args.device_uid else None
    if args.no_sign:
        blob = signing.build_provision([parse_entry(e) for e in args.entry], args.sequence, uid, None)
    else:
        with _keys(args, keyfile) as keys:
            blob = signing.build_provision([parse_entry(e, keys) for e in args.entry], args.sequence, uid, keys)
    args.output.write_bytes(blob)
    if not args.no_sign:
        args.output.chmod(0o600)
    print(f"wrote {args.output}: {len(blob)} bytes, sequence {args.sequence}, "
          f"{'unsigned (no-sign bootloaders only)' if args.no_sign else 'signed'}"
          f"{'' if args.no_sign else '; it may contain secrets, delete it after use'}")
    return 0


def make_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                     epilog=__doc__.split("\n\n", 1)[1],
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    def key_options(p, required=True):
        p.add_argument("--key-file", required=required, type=Path, help="encrypted .lckey file")
        p.add_argument("--passphrase-fd", type=int)
        p.add_argument("--passphrase-file", type=Path)
        p.add_argument("--no-keyring", action="store_true",
                       help="do not use a passphrase stored in the OS password store "
                            "(launchcore_keys.py remember; also LAUNCHCORE_NO_KEYRING=1)")

    for name, func, help_text in (("image", cmd_image, "sign packaged application images"),
                                  ("bundle", cmd_bundle, "sign the bootloader in update bundles")):
        p = sub.add_parser(name, help=help_text)
        key_options(p)
        p.add_argument("files", nargs="+", type=Path)
        p.add_argument("--output", type=Path, help="output file (one input only; default: in place)")
        p.add_argument("--suffix", help="write <input><suffix> instead of signing in place")
        p.add_argument("--resign", action="store_true", help="replace an existing signature")
        p.set_defaults(func=func)

    p = sub.add_parser("verify", help="check signatures against .pub files (no passphrase)")
    p.add_argument("--pub", action="append", required=True, help="trusted .pub file; repeatable")
    p.add_argument("files", nargs="+", type=Path)
    p.set_defaults(func=cmd_verify)

    p = sub.add_parser("provision", help="build a provisioning blob")
    key_options(p, required=False)
    p.add_argument("--sequence", required=True, type=lambda t: int(t, 0),
                   help="must exceed the sequence already on the board")
    p.add_argument("--entry", action="append", default=[], metavar="TAG=KIND:VALUE",
                   help="TAG is a name (device-name, e2e-key, e2e-key-id, board-config, vehicle-id) "
                        "or a number; KIND is str, hex, u32, file or secret")
    p.add_argument("--device-uid", help="bind to this MCU UID (hex, as LCRP CAPS reports it)")
    p.add_argument("--no-sign", action="store_true", help="unsigned blob for a no-sign bench bootloader")
    p.add_argument("--output", required=True, type=Path)
    p.set_defaults(func=cmd_provision)
    return parser


def main(argv=None) -> int:
    args = make_parser().parse_args(argv)
    try:
        launchcore_venv.ensure(["cryptography"] + (["keyring"] if _needs_keyring(args) else []), __file__, argv)
    except launchcore_venv.BootstrapError as error:
        print(f"launchcore_sign: {error}", file=sys.stderr)
        return 2
    import launchcore_keyfile as keyfile
    if getattr(args, "command", "") == "provision" and not args.no_sign and args.key_file is None:
        print("launchcore_sign: provision needs --key-file (or --no-sign)", file=sys.stderr)
        return 2
    try:
        return args.func(args, keyfile)
    except (signing.SigningError, keyfile.KeyFileError, ValueError) as error:
        print(f"launchcore_sign: {error}", file=sys.stderr)
        return 1
    except OSError as error:
        print(f"launchcore_sign: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
