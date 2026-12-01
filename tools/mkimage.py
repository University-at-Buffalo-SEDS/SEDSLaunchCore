#!/usr/bin/env python3
from __future__ import annotations

import argparse
import hashlib
import struct
import sys
import zlib
from pathlib import Path
from typing import NamedTuple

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
# 128 bytes. STM32H7 (Cortex-M7, 166 entries), STM32H5 (H523: 149) and STM32U5
# (U585: 142) tables have more than 128 entries and need 0x400; STM32G4
# (Cortex-M4, at most 118) fits 0x200.
CPU_DEFAULT_HEADER_SIZE = {"cortex-m7": 0x400, "cortex-m33": 0x400}
# Where the vector table lives in a linked ELF: the section the startup file
# and LaunchCore's linker scripts use, else a sized symbol from the startup file.
ELF_VECTOR_SECTIONS = (".isr_vector", ".vectors")
ELF_VECTOR_SYMBOLS = ("g_pfnVectors", "__isr_vector", "__Vectors", "__vector_table")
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


class ElfVectorTable(NamedTuple):
    address: int
    count: int
    source: str


def elf_vector_table(path: Path) -> ElfVectorTable:
    """Locate the vector table in a little-endian ELF32 executable.

    Uses the size of the .isr_vector (or .vectors) section, else the size of a
    startup-file symbol such as g_pfnVectors. Raises SystemExit when neither is
    present, since the count is then unknown.
    """
    data = path.read_bytes()
    if data[:4] != b"\x7fELF" or len(data) < 52:
        raise SystemExit(f"--elf {path}: not an ELF file")
    if data[4] != 1 or data[5] != 1:
        raise SystemExit(f"--elf {path}: only little-endian ELF32 is supported")
    shoff = struct.unpack_from("<I", data, 0x20)[0]
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x2E)
    if shoff == 0 or shentsize < 40 or shoff + shnum * shentsize > len(data) or shstrndx >= shnum:
        raise SystemExit(f"--elf {path}: malformed section header table")
    sections = [struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize) for i in range(shnum)]

    def name_at(table: int, offset: int) -> str:
        start = sections[table][4] + offset
        end = data.index(b"\0", start)
        return data[start:end].decode("ascii", "replace")

    for name_off, sh_type, _flags, addr, _off, size, *_ in sections:
        if sh_type != 0 and name_at(shstrndx, name_off) in ELF_VECTOR_SECTIONS and size:
            return ElfVectorTable(addr, size // 4, f"section {name_at(shstrndx, name_off)}")
    for _name, sh_type, _flags, _addr, offset, size, link, _info, _align, entsize in sections:
        if sh_type != 2 or entsize < 16 or link >= shnum:  # SHT_SYMTAB
            continue
        for index in range(size // entsize):
            st_name, st_value, st_size = struct.unpack_from("<III", data, offset + index * entsize)
            if st_size and name_at(link, st_name) in ELF_VECTOR_SYMBOLS:
                return ElfVectorTable(st_value, st_size // 4, f"symbol {name_at(link, st_name)}")
    raise SystemExit(
        f"--elf {path}: no vector table found (no {'/'.join(ELF_VECTOR_SECTIONS)} section or "
        f"sized {'/'.join(ELF_VECTOR_SYMBOLS)} symbol); pass --vector-count instead"
    )


def report_vector_problem(message: str, policy: str) -> None:
    if policy == "error":
        raise SystemExit(
            f"mkimage.py: error: {message} (--check-vectors warn|off overrides this check)"
        )
    print(f"mkimage.py: warning: {message}", file=sys.stderr)


def check_vector_alignment(payload: bytes, args: argparse.Namespace) -> None:
    """Check the vector table against VTOR's alignment rule.

    The entry count comes from --vector-count, else the ELF given with --elf,
    else an estimate from the payload. VTOR needs the table aligned to its size
    rounded up to a power of two (at least 128 bytes); --check-vectors decides
    whether a misaligned table fails (default), warns or is ignored.
    """
    policy = args.check_vectors
    if policy == "off":
        return
    if args.vector_count is not None:
        count, source = args.vector_count, f"--vector-count {args.vector_count}"
    elif args.elf is not None:
        table = elf_vector_table(args.elf)
        linked_at = {args.vector_table}
        if args.copy_ram and args.load_addr:
            linked_at.add(args.load_addr)
        if table.address not in linked_at:
            report_vector_problem(
                f"{args.elf} links its vector table at 0x{table.address:08x} but "
                f"--vector-table is 0x{args.vector_table:08x}; was it linked for another slot?",
                policy)
            return
        count, source = table.count, f"{table.source} in {args.elf.name}"
        if not 2 <= count <= MAX_VECTORS:
            report_vector_problem(f"{source} holds {count} vectors, outside 2..{MAX_VECTORS}",
                                  policy)
            return
    else:
        code_base = args.load_addr if args.copy_ram and args.load_addr else args.vector_table
        count = count_vectors(payload, code_base)
        if not count:
            return
        source = "the payload's vector table (estimated; pass --elf or --vector-count to be exact)"
    required = vector_table_alignment(count)
    if args.vector_table % required == 0:
        return
    report_vector_problem(
        f"{source}: {count} vectors need 0x{required:x}-byte VTOR alignment, but "
        f"--vector-table 0x{args.vector_table:08x} is only aligned to "
        f"0x{args.vector_table & -args.vector_table:x}; use a header size of at least "
        f"0x{required:x} (slot base aligned to 0x{required:x})",
        policy)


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
                                      "and vector alignment (0x400 for cortex-m7 and "
                                      "cortex-m33, 0x200 otherwise)")
    parser.add_argument("--vector-count", type=parse_u32,
                        help="number of vector-table entries (16 exceptions + interrupts); "
                             "overrides --elf and the payload estimate")
    parser.add_argument("--elf", type=Path,
                        help="linked application ELF: the vector count is the size of its "
                             ".isr_vector section (or g_pfnVectors symbol), and the table "
                             "must be linked at --vector-table (or --load-addr)")
    parser.add_argument("--check-vectors", choices=("off", "warn", "error"), default="error",
                        help="what a vector table that VTOR cannot use does: fail the build "
                             "(error, default), print a warning (warn) or nothing (off)")
    parser.add_argument("--min-bootloader-version", type=parse_u32, default=1)
    parser.add_argument("--xip", action="store_true")
    parser.add_argument("--copy-ram", action="store_true")
    signing_mode = parser.add_mutually_exclusive_group()
    signing_mode.add_argument("--sign-key", type=Path, metavar="KEYFILE",
                              help="sign the image with this encrypted key file (.lckey); asks for the "
                                   "passphrase unless given or remembered in the OS password store. Without it the image is left for launchcore_sign.py image")
    signing_mode.add_argument("--no-sign", action="store_true",
                              help="label the image as unsigned on purpose, for a no-sign (bench) "
                                   "bootloader; signing bootloaders refuse it")
    parser.add_argument("--passphrase-fd", type=int, help="with --sign-key: read the passphrase from this fd")
    parser.add_argument("--passphrase-file", type=Path, help="with --sign-key: read the passphrase from this file")
    parser.add_argument("--no-keyring", action="store_true",
                        help="with --sign-key: do not use a passphrase stored in the OS password store "
                             "(launchcore_keys.py remember; also LAUNCHCORE_NO_KEYRING=1)")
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
    image = packed_header + padding + payload
    if args.no_sign or args.sign_key is not None:
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import launchcore_signing as signing
    if args.no_sign:
        image = signing.mark_nosign(image)
        print("mkimage.py: warning: NO-SIGN image: only a no-sign (bench) bootloader runs it; "
              "signing bootloaders refuse it", file=sys.stderr)
    elif args.sign_key is not None:
        import launchcore_venv
        try:
            launchcore_venv.ensure(["cryptography"], __file__)
        except launchcore_venv.BootstrapError as error:
            raise SystemExit(f"mkimage.py: {error}")
        import launchcore_keyfile as keyfile
        source = keyfile.PassphraseSource(fd=args.passphrase_fd, file=args.passphrase_file)
        import launchcore_keystore as keystore
        store = keystore.store_for(args.no_keyring)
        try:
            with keystore.open_keys(args.sign_key, source, store) as keys:
                image = signing.sign_image(image, keys)
                print(f"mkimage.py: signed {args.output.name} with key id 0x{keys.key_id:08x}")
        except (keyfile.KeyFileError, signing.SigningError) as error:
            raise SystemExit(f"mkimage.py: {error}")
    args.output.write_bytes(image)


if __name__ == "__main__":
    main()
