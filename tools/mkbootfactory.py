#!/usr/bin/env python3
"""The SWD file for a board with two bootloader copies (docs/two_bootloader_copies.md):
the first stage, and the bootloader bundle in both copies, marked as confirmed.

    mkbootfactory.py --first-stage first.bin --bundle boot.lcbundle \\
        --copy 0x080A0000 --copy 0x080E0000 --copy-size 0x20000 --output boot.hex
"""
import argparse
import struct
import sys
import zlib
from pathlib import Path

# bootloader/include/launchcore/first_stage.h
HEADER_MAGIC = 0x4C43424E
IMAGE_OFFSET = 256
CONFIRMED = struct.pack("<I", 0x444E4F43) * 8


def intel_hex(parts: list) -> str:
    """parts: [(address, bytes)]. Only these bytes are programmed."""
    def record(kind: int, address: int, data: bytes) -> str:
        raw = bytes([len(data), address >> 8 & 0xFF, address & 0xFF, kind]) + data
        return ":" + (raw + bytes([-sum(raw) & 0xFF])).hex().upper()
    lines, upper = [], None
    for base, data in sorted(parts):
        for at in range(0, len(data), 32):
            address = base + at
            if address >> 16 != upper:
                upper = address >> 16
                lines.append(record(4, 0, struct.pack(">H", upper)))
            lines.append(record(0, address & 0xFFFF, data[at:at + 32]))
    return "\n".join(lines + [record(1, 0, b"")]) + "\n"


def check_bundle(bundle: bytes, copy_size: int) -> None:
    if len(bundle) < IMAGE_OFFSET + 8:
        raise ValueError("not a bootloader bundle: too short")
    magic, = struct.unpack_from("<I", bundle)
    offset, size, _, crc = struct.unpack_from("<4I", bundle, 12)
    if magic != HEADER_MAGIC or offset != IMAGE_OFFSET or size == 0:
        raise ValueError("not a bootloader bundle")
    if IMAGE_OFFSET + size != len(bundle):
        raise ValueError("the bundle holds more than a bootloader")
    if size > copy_size - IMAGE_OFFSET - 64:
        raise ValueError(f"the bootloader is {size} bytes; a copy holds {copy_size - IMAGE_OFFSET - 64}")
    if zlib.crc32(bundle[offset:]) != crc:
        raise ValueError("the bootloader does not match its CRC-32")


def build(first_stage: bytes, first_stage_base: int, bundle: bytes, copies: list, copy_size: int) -> list:
    check_bundle(bundle, copy_size)
    pad = lambda data: data + b"\xFF" * (-len(data) % 32)  # whole flash words
    parts = [(first_stage_base, pad(first_stage))]
    for base in copies:
        parts += [(base, pad(bundle)), (base + copy_size - len(CONFIRMED), CONFIRMED)]
    return parts


def main() -> int:
    number = lambda text: int(text, 0)
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--first-stage", type=Path, required=True)
    p.add_argument("--first-stage-base", type=number, default=0x08000000)
    p.add_argument("--bundle", type=Path, required=True)
    p.add_argument("--copy", type=number, action="append", required=True, help="give it twice")
    p.add_argument("--copy-size", type=number, required=True)
    p.add_argument("--output", type=Path, required=True)
    a = p.parse_args()
    if len(a.copy) != 2:
        p.error("give --copy twice")
    try:
        parts = build(a.first_stage.read_bytes(), a.first_stage_base, a.bundle.read_bytes(), a.copy, a.copy_size)
    except (OSError, ValueError) as error:
        print(f"mkbootfactory: {error}", file=sys.stderr)
        return 1
    a.output.write_text(intel_hex(parts))
    print(f"mkbootfactory: {a.output.name}: first stage and two bootloader copies")
    return 0


if __name__ == "__main__":
    sys.exit(main())
