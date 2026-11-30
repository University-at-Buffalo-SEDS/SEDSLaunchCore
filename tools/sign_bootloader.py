#!/usr/bin/env python3
"""Create keys for, sign, and verify LaunchCore bootloader images (HMAC-SHA256).

    signature = HMAC-SHA256(key, SHA-256(bootloader.bin))      32 bytes

This is what bootloader/src/bootloader_signature_hmac.c (and the H7-Prototype
bootloader) verifies: platform_verify_bootloader_signature() receives the
SHA-256 of the staged bootloader and the bundle's signature field.

    sign_bootloader.py keygen --output ~/keys/board_bootloader.key
    sign_bootloader.py sign --key-file ~/keys/board_bootloader.key \\
        --bootloader build/Bootloader.bin --output build/Bootloader.sig
    mkbundle.py --bootloader build/Bootloader.bin --bootloader-version 2 \\
        --bootloader-signature build/Bootloader.sig --output build/boot.lcbundle
    sign_bootloader.py verify --key-file ~/keys/board_bootloader.key \\
        --bundle build/boot.lcbundle

The key file holds 64 hex digits (a 32-byte key). HMAC is a shared secret:
whoever has the key file, or can read it out of the bootloader, can sign
bootloaders. Keep key files out of version control; see docs/security_model.md.
"""

from __future__ import annotations

import argparse
import hashlib
import hmac
import os
import secrets
import stat
import struct
import sys
import tempfile
import zlib
from pathlib import Path

KEY_BYTES = 32
SIGNATURE_BYTES = 32
BUNDLE_MAGIC = 0x4C43424E
BUNDLE_VERSION = 1
# launchcore_bundle_header_t (bootloader/include/launchcore/bundle.h), as
# written by tools/mkbundle.py.
BUNDLE_HEADER = struct.Struct("<IHHIIIII32s64sIII32sI")
BUNDLE_FIELDS = (
    "magic", "version", "header_size", "total_size", "bootloader_offset", "bootloader_size",
    "bootloader_version", "bootloader_crc32", "bootloader_sha256", "bootloader_signature",
    "bootloader_signature_size", "app_offset", "app_size", "app_sha256", "header_crc32",
)


class SignError(RuntimeError):
    pass


def parse_key(text: str, source: str = "key") -> bytes:
    text = text.strip()
    if text.lower().startswith("0x"):
        text = text[2:]
    if len(text) != KEY_BYTES * 2:
        raise SignError(f"{source}: key file must contain exactly {KEY_BYTES * 2} hex digits")
    try:
        key = bytes.fromhex(text)
    except ValueError as error:
        raise SignError(f"{source}: key file must contain only hex digits") from error
    if key in (bytes(KEY_BYTES), b"\xff" * KEY_BYTES):
        raise SignError(f"{source}: all-0x00/0xFF key; generate one with 'keygen'")
    return key


def load_key(path: Path) -> bytes:
    if os.name == "posix":
        mode = path.stat().st_mode
        if mode & (stat.S_IRWXG | stat.S_IRWXO):
            print(f"sign_bootloader: warning: {path} is accessible by group/others "
                  f"(mode {stat.S_IMODE(mode):03o}); chmod 600 it", file=sys.stderr)
    return parse_key(path.read_text(encoding="ascii"), str(path))


def generate_key(path: Path, force: bool = False) -> None:
    """Write a fresh random key, readable only by the owner. Never overwrites
    an existing file unless force is set."""
    text = (secrets.token_bytes(KEY_BYTES).hex() + "\n").encode("ascii")
    path.parent.mkdir(parents=True, exist_ok=True)
    if not force:
        try:
            fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        except FileExistsError as error:
            raise SignError(f"{path} already exists; refusing to overwrite a key (use --force)") from error
        with os.fdopen(fd, "wb") as handle:
            handle.write(text)
        os.chmod(path, 0o600)
        return
    fd, tmp_name = tempfile.mkstemp(prefix=".keygen-", dir=path.parent)
    try:
        os.chmod(tmp_name, 0o600)
        with os.fdopen(fd, "wb") as handle:
            handle.write(text)
        os.replace(tmp_name, path)
    except BaseException:
        if os.path.exists(tmp_name):
            os.unlink(tmp_name)
        raise


def compute_signature(key: bytes, bootloader: bytes) -> bytes:
    return hmac.new(key, hashlib.sha256(bootloader).digest(), hashlib.sha256).digest()


def verify_signature(key: bytes, bootloader: bytes, signature: bytes) -> bool:
    """The C verifier's rule: exactly 32 bytes equal to the HMAC."""
    if len(signature) != SIGNATURE_BYTES:
        return False
    return hmac.compare_digest(compute_signature(key, bootloader), signature)


def parse_bundle(data: bytes) -> tuple[dict, bytes, bytes]:
    """Return (header, bootloader bytes, signature bytes) of a bundle."""
    if len(data) < BUNDLE_HEADER.size:
        raise SignError("bundle is shorter than its header")
    header = dict(zip(BUNDLE_FIELDS, BUNDLE_HEADER.unpack_from(data)))
    if header["magic"] != BUNDLE_MAGIC:
        raise SignError(f"bad bundle magic 0x{header['magic']:08X}")
    if header["version"] != BUNDLE_VERSION:
        raise SignError(f"unsupported bundle version {header['version']}")
    if zlib.crc32(data[:BUNDLE_HEADER.size - 4]) & 0xFFFFFFFF != header["header_crc32"]:
        raise SignError("bundle header CRC mismatch")
    start, size = header["bootloader_offset"], header["bootloader_size"]
    if size == 0:
        raise SignError("bundle carries no bootloader")
    if start + size > len(data):
        raise SignError("bundle bootloader runs past the end of the file")
    bootloader = data[start:start + size]
    if zlib.crc32(bootloader) & 0xFFFFFFFF != header["bootloader_crc32"]:
        raise SignError("bundle bootloader CRC32 mismatch")
    if hashlib.sha256(bootloader).digest() != header["bootloader_sha256"]:
        raise SignError("bundle bootloader SHA-256 mismatch")
    sig_size = header["bootloader_signature_size"]
    if sig_size > len(header["bootloader_signature"]):
        raise SignError("bundle signature size exceeds the signature field")
    return header, bootloader, header["bootloader_signature"][:sig_size]


def command_keygen(args: argparse.Namespace) -> int:
    generate_key(args.output, args.force)
    print(f"sign_bootloader: wrote a new {KEY_BYTES}-byte key to {args.output} (mode 600). "
          "Keep it out of version control and back it up securely.")
    return 0


def command_sign(args: argparse.Namespace) -> int:
    bootloader = args.bootloader.read_bytes()
    if not bootloader:
        raise SignError(f"{args.bootloader} is empty")
    if args.max_size is not None and len(bootloader) > args.max_size:
        raise SignError(f"bootloader is {len(bootloader)} bytes; the bootloader region holds {args.max_size}")
    signature = compute_signature(load_key(args.key_file), bootloader)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(signature)
    print(f"sign_bootloader: {args.output}: {len(bootloader)} bytes signed, "
          f"signature {signature.hex()[:16]}...")
    return 0


def command_verify(args: argparse.Namespace) -> int:
    key = load_key(args.key_file)
    if args.bundle is not None:
        if args.bootloader is not None or args.signature is not None:
            raise SignError("use either --bundle or --bootloader with --signature")
        _, bootloader, signature = parse_bundle(args.bundle.read_bytes())
        what = str(args.bundle)
    else:
        if args.bootloader is None or args.signature is None:
            raise SignError("verify needs --bundle, or --bootloader and --signature")
        bootloader, signature = args.bootloader.read_bytes(), args.signature.read_bytes()
        what = str(args.bootloader)
    if not verify_signature(key, bootloader, signature):
        print(f"sign_bootloader: {what}: signature INVALID", file=sys.stderr)
        return 1
    print(f"sign_bootloader: {what}: signature valid")
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)

    keygen = sub.add_parser("keygen", help="write a fresh random key file (mode 600)")
    keygen.add_argument("--output", required=True, type=Path)
    keygen.add_argument("--force", action="store_true", help="replace an existing key file")
    keygen.set_defaults(func=command_keygen)

    sign = sub.add_parser("sign", help="write the 32-byte signature mkbundle.py --bootloader-signature takes")
    sign.add_argument("--key-file", required=True, type=Path)
    sign.add_argument("--bootloader", required=True, type=Path)
    sign.add_argument("--output", required=True, type=Path)
    sign.add_argument("--max-size", type=lambda text: int(text, 0),
                      help="reject bootloaders larger than this (LAUNCHCORE_BOOTLOADER_SIZE)")
    sign.set_defaults(func=command_sign)

    verify = sub.add_parser("verify", help="check a signature or a bundle's bootloader signature")
    verify.add_argument("--key-file", required=True, type=Path)
    verify.add_argument("--bootloader", type=Path)
    verify.add_argument("--signature", type=Path)
    verify.add_argument("--bundle", type=Path)
    verify.set_defaults(func=command_verify)

    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except (OSError, SignError) as error:
        print(f"sign_bootloader: {error}", file=sys.stderr)
        return 1 if isinstance(error, SignError) else 2


if __name__ == "__main__":
    raise SystemExit(main())
