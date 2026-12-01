#!/usr/bin/env python3
import argparse
import hashlib
import struct
import sys
import zlib
from pathlib import Path

BUNDLE_MAGIC = 0x4C43424E
BUNDLE_VERSION = 1
IMAGE_MAGIC = 0x4C43494D
SIGNATURE_MAX_SIZE = 64
HEADER_FORMAT = "<IHHIIIII32s64sIII32s"
HEADER_SIZE = struct.calcsize(HEADER_FORMAT) + 4
ARTIFACT_ALIGNMENT = 256


def align(value: int) -> int:
    return (value + ARTIFACT_ALIGNMENT - 1) & ~(ARTIFACT_ALIGNMENT - 1)


def main() -> None:
    parser = argparse.ArgumentParser(description="Create a streamed LaunchCore update bundle.")
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--bootloader", type=Path)
    parser.add_argument("--bootloader-version", type=lambda value: int(value, 0))
    signature = parser.add_mutually_exclusive_group()
    signature.add_argument("--bootloader-signature", type=Path,
                           help="raw 64-byte Ed25519 signature of the bootloader message")
    signature.add_argument("--sign-key", type=Path, metavar="KEYFILE",
                           help="sign the bootloader with this encrypted key file (.lckey)")
    signature.add_argument("--no-sign", action="store_true",
                           help="unsigned bootloader, accepted only by no-sign (bench) bootloaders")
    parser.add_argument("--passphrase-fd", type=int)
    parser.add_argument("--passphrase-file", type=Path)
    parser.add_argument("--no-keyring", action="store_true",
                        help="do not use a passphrase stored in the OS password store "
                             "(launchcore_keys.py remember; also LAUNCHCORE_NO_KEYRING=1)")
    parser.add_argument("--app", type=Path, help="Packaged LaunchCore application image.")
    args = parser.parse_args()
    if args.bootloader is None and args.app is None:
        parser.error("at least one of --bootloader or --app is required")
    if args.bootloader is not None and (args.bootloader_version is None or
                                        not (args.bootloader_signature or args.sign_key or args.no_sign)):
        parser.error("bootloader bundles require --bootloader-version and one of --sign-key, "
                     "--bootloader-signature or --no-sign")

    bootloader = args.bootloader.read_bytes() if args.bootloader else b""
    signature = args.bootloader_signature.read_bytes() if args.bootloader_signature else b""
    if args.bootloader_signature and len(signature) != SIGNATURE_MAX_SIZE:
        parser.error(f"an Ed25519 bootloader signature is {SIGNATURE_MAX_SIZE} bytes")
    app = args.app.read_bytes() if args.app else b""
    if app and (len(app) < 48 or struct.unpack_from("<I", app)[0] != IMAGE_MAGIC):
        parser.error("--app must be a packaged LaunchCore image")
    if app:
        app_signed = bool(struct.unpack_from("<I", app, 64)[0] & (1 << 2))
        if (args.sign_key or args.bootloader_signature) and not app_signed:
            parser.error("signed bundle with an unsigned --app: sign the image first (launchcore_sign.py image)")

    bootloader_offset = align(HEADER_SIZE) if bootloader else 0
    app_offset = align((bootloader_offset + len(bootloader)) if bootloader else HEADER_SIZE) if app else 0
    total_size = (app_offset + len(app)) if app else (bootloader_offset + len(bootloader))
    app_sha256 = app[16:48] if app else bytes(32)
    values = (
        BUNDLE_MAGIC,
        BUNDLE_VERSION,
        HEADER_SIZE,
        total_size,
        bootloader_offset,
        len(bootloader),
        args.bootloader_version or 0,
        zlib.crc32(bootloader) & 0xFFFFFFFF,
        hashlib.sha256(bootloader).digest() if bootloader else bytes(32),
        signature.ljust(SIGNATURE_MAX_SIZE, b"\0"),
        len(signature),
        app_offset,
        len(app),
        app_sha256,
    )
    header_without_crc = struct.pack(HEADER_FORMAT, *values)
    header = header_without_crc + struct.pack("<I", zlib.crc32(header_without_crc) & 0xFFFFFFFF)
    bundle = bytearray(header)
    if bootloader:
        bundle.extend(bytes(bootloader_offset - len(bundle)))
        bundle.extend(bootloader)
    if app:
        bundle.extend(bytes(app_offset - len(bundle)))
        bundle.extend(app)
    if args.sign_key is not None and bootloader:
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import launchcore_venv
        try:
            launchcore_venv.ensure(["cryptography"], __file__)
        except launchcore_venv.BootstrapError as error:
            raise SystemExit(f"mkbundle.py: {error}")
        import launchcore_keyfile as keyfile
        import launchcore_signing as signing
        source = keyfile.PassphraseSource(fd=args.passphrase_fd, file=args.passphrase_file)
        import launchcore_keystore as keystore
        store = keystore.store_for(args.no_keyring)
        try:
            with keystore.open_keys(args.sign_key, source, store) as keys:
                bundle = bytearray(signing.sign_bundle(bytes(bundle), keys))
                print(f"mkbundle.py: signed the bootloader with key id 0x{keys.key_id:08x}")
        except (keyfile.KeyFileError, signing.SigningError) as error:
            raise SystemExit(f"mkbundle.py: {error}")
    if args.no_sign and bootloader:
        print("mkbundle.py: warning: NO-SIGN bootloader bundle: only no-sign (bench) bootloaders accept it",
              file=sys.stderr)
    args.output.write_bytes(bundle)


if __name__ == "__main__":
    main()
