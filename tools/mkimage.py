#!/usr/bin/env python3
from __future__ import annotations

import argparse
import hashlib
import struct
import sys
import zlib
from pathlib import Path

IMAGE_MAGIC = 0x4C43494D
HEADER_VERSION = 1
HEADER_FORMAT_WITHOUT_CRC = "<IHHII32sIIIIIIIIIIII64s"
HEADER_STRUCT_SIZE = struct.calcsize(HEADER_FORMAT_WITHOUT_CRC) + 4
DEFAULT_HEADER_SIZE = 0x200
DEFAULT_VECTOR_ALIGNMENT = 0x200
FLAG_XIP = 1 << 0
FLAG_COPY_RAM = 1 << 1
# Default header size (= vector-table offset in the slot) per core. VTOR needs
# the vector table aligned to its size rounded up to a power of two, at least
# 128 bytes. STM32H7 (Cortex-M7) tables have 150+ entries and need 0x400.
CPU_DEFAULT_HEADER_SIZE = {"cortex-m7": 0x400}
MIN_VECTOR_ALIGNMENT = 0x80
MAX_VECTORS = 512  # 16 exceptions + 496 interrupts, the ARMv7-M/ARMv8-M maximum


def parse_u32(text: str) -> int:
    return int(text, 0)


def parse_version(text: str) -> tuple[int, int, int, int]:
    parts = [int(p) for p in text.split(".")]
    if not 1 <= len(parts) <= 4:
        raise argparse.ArgumentTypeError("version must be major.minor.patch[.build]")
    return tuple((parts + [0, 0, 0, 0])[:4])


def default_header_size(cpu: str | None) -> int:
    if cpu is None:
        return DEFAULT_HEADER_SIZE
    return CPU_DEFAULT_HEADER_SIZE.get(cpu.lower(), DEFAULT_HEADER_SIZE)


def vector_table_alignment(vector_count: int) -> int:
    """VTOR alignment a table of vector_count entries needs."""
    alignment = MIN_VECTOR_ALIGNMENT
    while alignment < vector_count * 4:
        alignment <<= 1
    return alignment


def count_vectors(payload: bytes, code_base: int) -> int:
    """Estimate the vector-table length from the payload.

    Entries after the initial stack pointer are counted while they are zero
    (reserved) or Thumb addresses inside the payload; trailing zeros are
    dropped. Handlers outside the payload (e.g. ITCM) end the scan early, so
    the estimate can be short but does not overshoot a real table. Returns 0
    when the reset vector does not point into the payload.
    """
    code_end = code_base + len(payload)
    last = 0
    for index in range(1, min(MAX_VECTORS, len(payload) // 4)):
        word = struct.unpack_from("<I", payload, index * 4)[0]
        if word == 0:
            if index == 1:
                return 0
            continue
        if not (word & 1 and code_base <= (word & ~1) < code_end):
            if index == 1:
                return 0
            break
        last = index
    return last + 1 if last else 0


def check_vector_alignment(payload: bytes, args: argparse.Namespace) -> None:
    if args.vector_count is not None:
        required = vector_table_alignment(args.vector_count)
        if args.vector_table % required:
            raise SystemExit(
                f"--vector-table 0x{args.vector_table:08x} is not aligned to 0x{required:x} "
                f"bytes, which VTOR needs for {args.vector_count} vectors; use a header "
                f"size of at least 0x{required:x}"
            )
        return
    if args.check_vectors == "off":
        return
    code_base = args.load_addr if args.copy_ram and args.load_addr else args.vector_table
    detected = count_vectors(payload, code_base)
    if not detected:
        return
    required = vector_table_alignment(detected)
    if args.vector_table % required == 0:
        return
    message = (
        f"the payload's vector table appears to have {detected} entries, which needs "
        f"0x{required:x}-byte VTOR alignment, but --vector-table 0x{args.vector_table:08x} "
        f"is only aligned to 0x{args.vector_table & -args.vector_table:x}; pass "
        f"--vector-count to confirm or raise --header-size"
    )
    if args.check_vectors == "error":
        raise SystemExit(message)
    print(f"mkimage.py: warning: {message}", file=sys.stderr)


def header_without_crc(payload: bytes, args: argparse.Namespace) -> bytes:
    major, minor, patch, build = parse_version(args.version)
    flags = 0
    if args.xip:
        flags |= FLAG_XIP
    if args.copy_ram:
        flags |= FLAG_COPY_RAM
    entry = args.entry if args.entry is not None else struct.unpack_from("<I", payload, 4)[0]
    values = [
        IMAGE_MAGIC,
        HEADER_VERSION,
        args.header_size,
        len(payload),
        zlib.crc32(payload) & 0xFFFFFFFF,
        hashlib.sha256(payload).digest(),
        major,
        minor,
        patch,
        build,
        flags,
        args.slot_base,
        args.vector_table,
        args.load_addr,
        entry,
        args.min_bootloader_version,
        0,
        0,
        bytes(64),
    ]
    return struct.pack(HEADER_FORMAT_WITHOUT_CRC, *values)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--slot-base", required=True, type=parse_u32)
    parser.add_argument("--vector-table", required=True, type=parse_u32)
    parser.add_argument("--load-addr", type=parse_u32, default=0)
    parser.add_argument("--entry", type=parse_u32)
    parser.add_argument("--version", required=True)
    parser.add_argument("--header-size", type=parse_u32,
                        help="bytes before the vector table (default 0x200, or the --cpu default)")
    parser.add_argument("--vector-alignment", type=parse_u32,
                        help="required vector-table alignment (default 0x200, or the --cpu default)")
    parser.add_argument("--cpu", help="core, e.g. cortex-m7: selects the default header size "
                                      "and vector alignment (0x400 for cortex-m7)")
    parser.add_argument("--vector-count", type=parse_u32,
                        help="number of vector-table entries; fails unless --vector-table "
                             "meets the VTOR alignment this implies")
    parser.add_argument("--check-vectors", choices=("off", "warn", "error"), default="warn",
                        help="when --vector-count is not given, estimate it from the payload "
                             "and warn (default) or fail on a misaligned table")
    parser.add_argument("--min-bootloader-version", type=parse_u32, default=1)
    parser.add_argument("--xip", action="store_true")
    parser.add_argument("--copy-ram", action="store_true")
    args = parser.parse_args()
    if args.header_size is None:
        args.header_size = default_header_size(args.cpu)
    if args.vector_alignment is None:
        args.vector_alignment = default_header_size(args.cpu) if args.cpu else DEFAULT_VECTOR_ALIGNMENT
    if args.vector_count is not None and not 2 <= args.vector_count <= MAX_VECTORS:
        raise SystemExit(f"--vector-count must be between 2 and {MAX_VECTORS}")
    if args.header_size < HEADER_STRUCT_SIZE:
        raise SystemExit(f"--header-size must be at least {HEADER_STRUCT_SIZE}")
    if args.vector_alignment == 0 or args.vector_alignment & (args.vector_alignment - 1):
        raise SystemExit("--vector-alignment must be a non-zero power of two")
    if args.vector_table % args.vector_alignment:
        raise SystemExit(
            f"--vector-table must be aligned to 0x{args.vector_alignment:x} bytes"
        )
    if args.vector_table != args.slot_base + args.header_size:
        raise SystemExit(
            "--vector-table must equal --slot-base + --header-size so the "
            "packaged payload is written at its linked address"
        )

    payload = args.input.read_bytes()
    if len(payload) < 8:
        raise SystemExit("input must contain at least an initial stack pointer and reset vector")
    check_vector_alignment(payload, args)
    hdr = header_without_crc(payload, args)
    header_crc = zlib.crc32(hdr) & 0xFFFFFFFF
    packed_header = hdr + struct.pack("<I", header_crc)
    padding = bytes(args.header_size - len(packed_header))
    args.output.write_bytes(packed_header + padding + payload)


if __name__ == "__main__":
    main()
