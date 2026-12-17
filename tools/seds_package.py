#!/usr/bin/env python3
"""Firmware packages (.seds): one file with everything a board needs, the same
format for every board (docs/seds_package.md).

    seds_package.py make --board H7-Prototype --image A=a.launchcore.img \\
        --image B=b.launchcore.img --bootloader-bundle boot.lcbundle --output fw.seds
    seds_package.py show fw.seds
"""
import argparse
import hashlib
import io
import json
import struct
import sys
import zipfile
from pathlib import Path

FORMAT = 1
IMAGE_MAGIC, BUNDLE_MAGIC = 0x4C43494D, 0x4C43424E
ZIP_DATE = (1980, 1, 1, 0, 0, 0)  # the same input gives the same file


class PackageError(RuntimeError):
    pass


def image_facts(name: str, data: bytes) -> dict:
    """launchcore_image_header_t: version, slot base, signed."""
    if len(data) < 164 or struct.unpack_from("<I", data)[0] != IMAGE_MAGIC:
        raise PackageError(f"{name}: not a LaunchCore image")
    size, = struct.unpack_from("<I", data, 8)
    header_size, = struct.unpack_from("<H", data, 6)
    if len(data) != header_size + size or hashlib.sha256(data[header_size:]).digest() != data[16:48]:
        raise PackageError(f"{name}: damaged image")
    major, minor, patch, _, flags, base = struct.unpack_from("<6I", data, 48)
    return {"version": f"{major}.{minor}.{patch}", "base": base, "signed": bool(flags & 4)}


def bundle_facts(name: str, data: bytes) -> dict:
    """launchcore_bundle_header_t: bootloader version, signed."""
    if len(data) < 172 or struct.unpack_from("<I", data)[0] != BUNDLE_MAGIC:
        raise PackageError(f"{name}: not a LaunchCore bundle")
    offset, size, version = struct.unpack_from("<3I", data, 12)
    signature_size, _, app_size = struct.unpack_from("<3I", data, 124)
    if size == 0 or app_size != 0:
        raise PackageError(f"{name}: the bundle must carry a bootloader and nothing else")
    if hashlib.sha256(data[offset:offset + size]).digest() != data[28:60]:
        raise PackageError(f"{name}: damaged bootloader")
    return {"version": version, "signed": signature_size != 0}


def make(board: str, images: dict, bundle: bytes = None) -> bytes:
    """images: {"A": bytes, "B": bytes}; a board with one slot has only "A"."""
    if "A" not in images:
        raise PackageError("a package needs the slot A image")
    facts = {slot: image_facts(f"slot {slot}", data) for slot, data in sorted(images.items())}
    members = {f"slot{slot}.launchcore.img": images[slot] for slot in facts}
    versions = {f["version"] for f in facts.values()}
    signed = {f["signed"] for f in facts.values()}
    if len(versions) != 1:
        raise PackageError(f"the images have different versions: {', '.join(sorted(versions))}")
    if len({f["base"] for f in facts.values()}) != len(facts):
        raise PackageError("two images are linked for the same slot")
    manifest = {"format": FORMAT, "board": board, "app_version": versions.pop(),
                "images": {slot: f"slot{slot}.launchcore.img" for slot in facts},
                "slot_base": {slot: f"0x{f['base']:08X}" for slot, f in facts.items()}}
    if bundle is not None:
        boot = bundle_facts("bootloader bundle", bundle)
        signed.add(boot["signed"])
        members["bootloader.lcbundle"] = bundle
        manifest["bootloader_version"] = boot["version"]
        manifest["bootloader_bundle"] = "bootloader.lcbundle"
    if len(signed) != 1:
        raise PackageError("signed and unsigned parts in one package")
    manifest["signed"] = signed.pop()
    manifest["sha256"] = {name: hashlib.sha256(data).hexdigest() for name, data in members.items()}
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in [("manifest.json", (json.dumps(manifest, indent=2) + "\n").encode()), *members.items()]:
            info = zipfile.ZipInfo(name, ZIP_DATE)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            archive.writestr(info, data)
    return out.getvalue()


def load(data: bytes, board: str = None) -> tuple:
    """(manifest, {member: bytes}), with every checksum checked."""
    try:
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            manifest = json.loads(archive.read("manifest.json"))
            if manifest["format"] != FORMAT:
                raise PackageError(f"unsupported package format {manifest['format']}")
            if board is not None and manifest["board"] != board:
                raise PackageError(f"the package is for {manifest['board']}, not {board}")
            names = list(manifest["images"].values())
            if manifest.get("bootloader_bundle"):
                names.append(manifest["bootloader_bundle"])
            members = {name: archive.read(name) for name in names}
            for name, content in members.items():
                if hashlib.sha256(content).hexdigest() != manifest["sha256"][name].lower():
                    raise PackageError(f"{name} does not match its SHA-256")
            return manifest, members
    except (KeyError, TypeError, AttributeError, ValueError, zipfile.BadZipFile) as error:
        raise PackageError(f"damaged package: {error}") from error


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    m = sub.add_parser("make")
    m.add_argument("--board", required=True, help="the name the board's update tools check")
    m.add_argument("--image", action="append", required=True, metavar="SLOT=FILE")
    m.add_argument("--bootloader-bundle", type=Path)
    m.add_argument("--output", type=Path, required=True)
    s = sub.add_parser("show")
    s.add_argument("file", type=Path)
    args = parser.parse_args(argv)
    try:
        if args.command == "show":
            print(json.dumps(load(args.file.read_bytes())[0], indent=2))
            return 0
        images = {}
        for item in args.image:
            slot, _, path = item.partition("=")
            if slot not in ("A", "B") or not path or slot in images:
                raise PackageError(f"--image {item}: give A=file and B=file")
            images[slot] = Path(path).read_bytes()
        bundle = args.bootloader_bundle.read_bytes() if args.bootloader_bundle else None
        args.output.write_bytes(make(args.board, images, bundle))
        print(f"{args.output.name}: written")
        return 0
    except (OSError, PackageError) as error:
        print(f"seds_package: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
