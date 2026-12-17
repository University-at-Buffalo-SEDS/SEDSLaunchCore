#!/usr/bin/env python3
"""LaunchCore recovery ("LCRP") client.

Installs a packaged slot-A LaunchCore image through a bootloader that runs
bootloader/src/recovery_lcrp.c (or a wire-compatible board transport). See
docs/recovery_protocol.md.

Frame (little endian):
    u32 magic 0x5052434C ("LCRP"), u8 version 1, u8 opcode, u16 length,
    u32 offset, u32 crc32, then `length` payload bytes (at most 256).
The CRC32 covers the first 12 header bytes, then the payload. Responses use
`opcode | 0x80`, carry the status in `offset` and an 8-byte payload
{u32 expected_offset, u32 slot_a_size}.

Recovery always installs a slot-A-linked image. DATA offsets and every
non-final DATA length are multiples of 16, which satisfies any board write
alignment up to 16 bytes.

Usage:
    launchcore_recover.py /dev/ttyACM0 build/app.slotA.launchcore.img --wait-for-bootloader 30
    launchcore_recover.py /dev/ttyACM0 --info

The transport is any object with write(bytes) and read(n) -> bytes, where read
returns fewer bytes (or b"") when nothing arrives within a short timeout;
reset_input_buffer() is used when present. pyserial is imported only when a
real serial port is opened.
"""

from __future__ import annotations

import argparse
import binascii
import hashlib
import io
import json
import shlex
import struct
import subprocess
import sys
import time
import zipfile
import zlib
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Optional, Protocol

MAGIC = 0x5052434C
MAGIC_BYTES = struct.pack("<I", MAGIC)
VERSION = 1
RESPONSE = 0x80
OP_INFO, OP_BEGIN, OP_DATA, OP_FINISH, OP_ABORT, OP_RESET = range(1, 7)
# Revision 2 (frame version unchanged); revision-1 bootloaders answer 1.
OP_CAPS, OP_PROV_BEGIN, OP_PROV_DATA, OP_PROV_COMMIT, OP_PROV_STATUS = range(7, 12)
OP_NAMES = {OP_INFO: "INFO", OP_BEGIN: "BEGIN", OP_DATA: "DATA", OP_FINISH: "FINISH",
            OP_ABORT: "ABORT", OP_RESET: "RESET", OP_CAPS: "CAPS", OP_PROV_BEGIN: "PROV_BEGIN",
            OP_PROV_DATA: "PROV_DATA", OP_PROV_COMMIT: "PROV_COMMIT", OP_PROV_STATUS: "PROV_STATUS"}
FINISH_STAY = 1
FEATURE_PROVISION, FEATURE_FINISH_STAY, FEATURE_DEVICE_UID = 1, 2, 4
SIGNING_MODES = {0: "no-sign", 1: "ed25519"}
HEADER = struct.Struct("<IBBHII")
RESPONSE_PAYLOAD = struct.Struct("<II")
MAX_CHUNK = 256
CHUNK_ALIGNMENT = 16
DEFAULT_CHUNK = 256
DEFAULT_BAUD = 115200

STATUS_NAMES = {
    0: "ok",
    1: "unknown command",
    2: "bad argument",
    3: "storage error",
    4: "bad state / offset",
    5: "bad image",
    6: "no space",
    7: "signature refused (missing, invalid, unknown key, or signed object on a no-sign bootloader)",
    8: "provisioning sequence not newer than the board's (rollback)",
    9: "provisioning blob is bound to another device",
}

# Per-operation response timeouts (seconds). BEGIN erases slot A (slow on
# external NOR) and FINISH validates CRC32 + SHA-256 over the whole image.
TIMEOUTS = {OP_INFO: 1.0, OP_BEGIN: 120.0, OP_DATA: 15.0, OP_FINISH: 60.0,
            OP_ABORT: 30.0, OP_RESET: 2.0, OP_CAPS: 2.0, OP_PROV_BEGIN: 2.0, OP_PROV_DATA: 5.0,
            OP_PROV_COMMIT: 30.0, OP_PROV_STATUS: 5.0}

# launchcore_image_header_t (bootloader/include/launchcore/image.h)
IMAGE_MAGIC = 0x4C43494D
IMAGE_HEADER = struct.Struct("<IHHII32sIIIIIIIIIIII64sI")
IMAGE_FIELDS = (
    "magic", "header_version", "header_size", "image_size", "image_crc32", "image_sha256",
    "version_major", "version_minor", "version_patch", "version_build", "image_flags",
    "slot_base_addr", "vector_table_addr", "load_addr", "entry_addr", "min_bootloader_version",
    "signature_key_id", "reserved1", "signature", "header_crc32",
)


class Transport(Protocol):
    def write(self, data: bytes) -> Any: ...
    def read(self, size: int = 1) -> bytes: ...


class RecoveryError(RuntimeError):
    """A protocol, transport or image error the user should see verbatim."""


class StatusError(RecoveryError):
    def __init__(self, operation: str, status: int, expected_offset: int):
        self.operation = operation
        self.status = status
        self.expected_offset = expected_offset
        name = STATUS_NAMES.get(status, "unknown status")
        super().__init__(f"{operation} failed: status {status} ({name}), "
                         f"board expects offset {expected_offset}")


# ---------------------------------------------------------------------------
# Image header
# ---------------------------------------------------------------------------

@dataclass(frozen=True)
class ImageHeader:
    fields: dict

    def __getattr__(self, name):
        try:
            return self.fields[name]
        except KeyError as error:
            raise AttributeError(name) from error

    @property
    def version(self) -> str:
        return f"{self.version_major}.{self.version_minor}.{self.version_patch}"


def parse_image_header(image: bytes, verify_payload: bool = True) -> ImageHeader:
    """Parse and validate a packaged LaunchCore image (header + payload)."""
    if len(image) < IMAGE_HEADER.size:
        raise RecoveryError(f"image is {len(image)} bytes; too short for a LaunchCore header")
    header = ImageHeader(dict(zip(IMAGE_FIELDS, IMAGE_HEADER.unpack_from(image))))
    if header.magic != IMAGE_MAGIC:
        raise RecoveryError(f"not a LaunchCore image (magic 0x{header.magic:08X})")
    if zlib.crc32(image[:IMAGE_HEADER.size - 4]) & 0xFFFFFFFF != header.header_crc32:
        raise RecoveryError("LaunchCore image header CRC mismatch")
    if header.header_size < IMAGE_HEADER.size or header.header_size + header.image_size != len(image):
        raise RecoveryError(
            f"image length {len(image)} != header_size {header.header_size} + "
            f"image_size {header.image_size}")
    if verify_payload:
        payload = image[header.header_size:]
        if zlib.crc32(payload) & 0xFFFFFFFF != header.image_crc32:
            raise RecoveryError("LaunchCore image payload CRC32 mismatch")
        if hashlib.sha256(payload).digest() != header.image_sha256:
            raise RecoveryError("LaunchCore image payload SHA-256 mismatch")
    return header


def image_bytes(data: bytes) -> bytes:
    """Recovery installs slot A: take that image out of a .seds package (docs/seds_package.md)."""
    if data[:4] != b"PK\x03\x04":
        return data
    try:
        with zipfile.ZipFile(io.BytesIO(data)) as package:
            manifest = json.loads(package.read("manifest.json"))
            if manifest["format"] != 1:
                raise RecoveryError(f"unsupported package format {manifest['format']}")
            member = manifest["images"]["A"]
            image = package.read(member)
            if hashlib.sha256(image).hexdigest() != manifest["sha256"][member].lower():
                raise RecoveryError(f"{member} does not match its SHA-256 in the package")
            return image
    except (KeyError, TypeError, AttributeError, ValueError, zipfile.BadZipFile) as error:
        raise RecoveryError(f"damaged package: {error}") from error


def check_image(image: bytes, slot_base: Optional[int] = None) -> ImageHeader:
    """Validate an image; with slot_base, refuse one linked for another slot."""
    header = parse_image_header(image)
    if slot_base is not None and header.slot_base_addr != slot_base:
        raise RecoveryError(
            f"image is linked for slot base 0x{header.slot_base_addr:08X}; recovery only installs "
            f"slot-A images (0x{slot_base:08X}). Use the board's slotA image.")
    return header


# ---------------------------------------------------------------------------
# Framing
# ---------------------------------------------------------------------------

def frame_crc(prefix12: bytes, payload: bytes) -> int:
    return binascii.crc32(payload, binascii.crc32(prefix12)) & 0xFFFFFFFF


def encode_frame(opcode: int, offset: int = 0, payload: bytes = b"") -> bytes:
    if len(payload) > 0xFFFF:
        raise ValueError("payload too large")
    prefix = struct.pack("<IBBHI", MAGIC, VERSION, opcode, len(payload), offset & 0xFFFFFFFF)
    return prefix + struct.pack("<I", frame_crc(prefix, payload)) + payload


def decode_frame(data: bytes) -> tuple[int, int, bytes]:
    """Decode one complete frame. Returns (opcode, offset, payload)."""
    if len(data) < HEADER.size:
        raise RecoveryError("frame shorter than its header")
    magic, version, opcode, length, offset, checksum = HEADER.unpack_from(data)
    if magic != MAGIC:
        raise RecoveryError(f"bad frame magic 0x{magic:08X}")
    if version != VERSION:
        raise RecoveryError(f"unsupported LCRP version {version}")
    if len(data) != HEADER.size + length:
        raise RecoveryError(f"frame length mismatch ({len(data)} bytes, header says {length})")
    payload = bytes(data[HEADER.size:])
    if frame_crc(bytes(data[:12]), payload) != checksum:
        raise RecoveryError("frame CRC mismatch")
    return opcode, offset, payload


def _read_exact(port: Transport, length: int, deadline: float) -> bytes:
    data = bytearray()
    while len(data) < length:
        if time.monotonic() > deadline:
            raise TimeoutError("timed out waiting for the LaunchCore recovery response")
        chunk = port.read(length - len(data))
        if chunk:
            data.extend(chunk)
    return bytes(data)


def read_frame(port: Transport, timeout: float) -> tuple[int, int, bytes]:
    """Read one frame, skipping any noise before the magic (e.g. app log output)."""
    deadline = time.monotonic() + timeout
    window = b""
    while window != MAGIC_BYTES:
        window = (window + _read_exact(port, 1, deadline))[-4:]
    rest = _read_exact(port, HEADER.size - 4, deadline)
    length = struct.unpack_from("<H", rest, 2)[0]
    if length > MAX_CHUNK:
        raise RecoveryError(f"response claims an implausible {length}-byte payload")
    payload = _read_exact(port, length, deadline)
    return decode_frame(MAGIC_BYTES + rest + payload)


@dataclass(frozen=True)
class Response:
    status: int
    expected_offset: int
    slot_size: int
    extra: bytes = b""


def transact(port: Transport, opcode: int, offset: int = 0, payload: bytes = b"",
             timeout: Optional[float] = None) -> Response:
    """Send one request and wait for its matching response.

    Stale responses to other opcodes (e.g. queued INFO answers from the
    wait-for-bootloader loop) and corrupted frames are skipped.
    """
    timeout = TIMEOUTS.get(opcode, 5.0) if timeout is None else timeout
    port.write(encode_frame(opcode, offset, payload))
    deadline = time.monotonic() + timeout
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(f"timed out waiting for the {OP_NAMES.get(opcode, opcode)} response")
        try:
            response_opcode, status, body = read_frame(port, remaining)
        except RecoveryError:
            continue  # corrupted / partial frame or line noise: keep scanning
        if response_opcode != (opcode | RESPONSE):
            continue
        if len(body) < RESPONSE_PAYLOAD.size:
            raise RecoveryError(f"{OP_NAMES.get(opcode)} response payload is {len(body)} bytes")
        expected_offset, slot_size = RESPONSE_PAYLOAD.unpack_from(body)
        return Response(status, expected_offset, slot_size, bytes(body[RESPONSE_PAYLOAD.size:]))


def require_ok(response: Response, operation: str) -> Response:
    if response.status != 0:
        raise StatusError(operation, response.status, response.expected_offset)
    return response


# ---------------------------------------------------------------------------
# High level operations
# ---------------------------------------------------------------------------

def _drain(port: Transport) -> None:
    reset = getattr(port, "reset_input_buffer", None)
    if reset is not None:
        reset()


def wait_for_bootloader(port: Transport, seconds: float, interval: float = 0.02,
                        ready: Optional[Callable[[], bool]] = None,
                        log: Callable[[str], None] = lambda message: None) -> Response:
    """Send INFO repeatedly for up to `seconds` until the bootloader answers.

    A bootloader that is not already in recovery listens only for
    LAUNCHCORE_LCRP_LISTEN_WINDOW_MS (300 ms by default) after reset; a valid
    INFO in that window keeps it in recovery. When `ready` is given (e.g. "the
    reset command has finished"), keep polling and only return an answer
    received after ready() first returned True, so an answer from before a
    pending reset is not trusted.
    """
    deadline = time.monotonic() + seconds
    attempts = 0
    while time.monotonic() < deadline:
        is_ready = ready() if ready is not None else True
        attempts += 1
        try:
            response = transact(port, OP_INFO, timeout=max(interval, 0.005))
        except (TimeoutError, RecoveryError):
            if attempts % 50 == 0:
                log(f"waiting for the bootloader ({deadline - time.monotonic():.0f} s left)...")
            continue
        if response.status == 0 and is_ready:
            time.sleep(0.05)
            _drain(port)  # discard answers to queued INFO frames
            return response
    raise TimeoutError(
        f"bootloader did not answer INFO within {seconds:g} s. Reset the board (or erase the "
        "LaunchCore metadata so it stays in recovery) and check the port/wiring.")


def upload(port: Transport, image: bytes, chunk_size: int = DEFAULT_CHUNK,
           progress: Optional[Callable[[int, int], None]] = None,
           info: Optional[Response] = None, slot_base: Optional[int] = None, stay: bool = False) -> None:
    """Stream a slot-A image: INFO, BEGIN, DATA..., FINISH. Aborts on failure.

    stay=True asks a revision-2 bootloader to stay in recovery after FINISH
    (for provisioning); check caps().finish_stay first, older bootloaders
    reset anyway."""
    if chunk_size <= 0 or chunk_size > MAX_CHUNK or chunk_size % CHUNK_ALIGNMENT:
        raise ValueError(f"chunk size must be a multiple of {CHUNK_ALIGNMENT} up to {MAX_CHUNK}")
    check_image(image, slot_base)
    if info is None:
        info = require_ok(transact(port, OP_INFO), "INFO")
    if len(image) > info.slot_size:
        raise RecoveryError(f"image is {len(image)} bytes; recovery slot holds {info.slot_size}")
    require_ok(transact(port, OP_BEGIN, len(image)), "BEGIN")
    try:
        for offset in range(0, len(image), chunk_size):
            chunk = image[offset:offset + chunk_size]
            response = require_ok(transact(port, OP_DATA, offset, chunk), "DATA")
            if response.expected_offset != offset + len(chunk):
                raise RecoveryError(
                    f"board acknowledged offset {response.expected_offset}, "
                    f"expected {offset + len(chunk)}")
            if progress is not None:
                progress(response.expected_offset, len(image))
        require_ok(transact(port, OP_FINISH, FINISH_STAY if stay else 0), "FINISH")
    except BaseException:
        try:
            transact(port, OP_ABORT, timeout=2.0)
        except Exception:
            pass
        raise


@dataclass(frozen=True)
class Caps:
    """CAPS answer of a revision-2 bootloader."""
    revision: int
    features: int
    bootloader_version: int
    slot_a_base: int
    write_align: int
    signing_mode: int
    key_ids: tuple
    provision_max: int
    device_uid: bytes

    @property
    def provision(self) -> bool:
        return bool(self.features & FEATURE_PROVISION)

    @property
    def finish_stay(self) -> bool:
        return bool(self.features & FEATURE_FINISH_STAY)

    @property
    def has_device_uid(self) -> bool:
        return bool(self.features & FEATURE_DEVICE_UID)

    @property
    def signing(self) -> str:
        return SIGNING_MODES.get(self.signing_mode, f"unknown ({self.signing_mode})")

    def describe(self) -> str:
        keys = ", ".join(f"0x{k:08x}" for k in self.key_ids) or "none"
        uid = self.device_uid.hex() if self.has_device_uid else "not available"
        return (f"LCRP revision {self.revision}, bootloader version {self.bootloader_version}, "
                f"signing {self.signing} (keys {keys}), slot A 0x{self.slot_a_base:08X}, "
                f"write align {self.write_align}, provisioning "
                f"{'up to ' + str(self.provision_max) + ' bytes' if self.provision else 'not supported'}, "
                f"device UID {uid}")


CAPS_PAYLOAD = struct.Struct("<IIIII4I16s")


def caps(port: Transport) -> Optional[Caps]:
    """CAPS, or None from a revision-1 bootloader (unknown command)."""
    response = transact(port, OP_CAPS)
    if response.status == 1:
        return None
    require_ok(response, "CAPS")
    if len(response.extra) < CAPS_PAYLOAD.size:
        raise RecoveryError(f"CAPS payload is {len(response.extra)} bytes")
    head, version, base, align, mode_word, k0, k1, k2, k3, uid = CAPS_PAYLOAD.unpack_from(response.extra)
    key_count = (mode_word >> 8) & 0xFF
    return Caps(head & 0xFFFF, head >> 16, version, base, align, mode_word & 0xFF,
                tuple([k0, k1, k2, k3][:min(key_count, 4)]), mode_word >> 16, uid)


@dataclass(frozen=True)
class ProvisionStatus:
    state: int  # 0 none, 1 valid, 2 corrupt, 3 unsupported
    sequence: int
    size: int
    key_id: int
    sha256: bytes

    def describe(self) -> str:
        if self.state != 1:
            return {0: "not provisioned", 2: "record CORRUPT", 3: "no provisioning region"}.get(
                self.state, f"state {self.state}")
        return (f"provisioned: sequence {self.sequence}, {self.size} bytes, key id 0x{self.key_id:08x}, "
                f"sha256 {self.sha256.hex()[:16]}...")


PROVISION_STATUS_PAYLOAD = struct.Struct("<IIII32s")


def _provision_status(response: Response) -> ProvisionStatus:
    if len(response.extra) < PROVISION_STATUS_PAYLOAD.size:
        raise RecoveryError(f"provisioning status payload is {len(response.extra)} bytes")
    return ProvisionStatus(*PROVISION_STATUS_PAYLOAD.unpack_from(response.extra))


def provision_status(port: Transport) -> ProvisionStatus:
    return _provision_status(require_ok(transact(port, OP_PROV_STATUS), "PROV_STATUS"))


def provision(port: Transport, blob: bytes, chunk_size: int = DEFAULT_CHUNK) -> ProvisionStatus:
    """Send a provisioning blob (PROV_BEGIN, PROV_DATA..., PROV_COMMIT) and
    check that the board now holds exactly it (SHA-256 match)."""
    if not 0 < chunk_size <= MAX_CHUNK:
        raise ValueError("bad chunk size")
    require_ok(transact(port, OP_PROV_BEGIN, len(blob)), "PROV_BEGIN")
    for offset in range(0, len(blob), chunk_size):
        chunk = blob[offset:offset + chunk_size]
        response = require_ok(transact(port, OP_PROV_DATA, offset, chunk), "PROV_DATA")
        if response.expected_offset != offset + len(chunk):
            raise RecoveryError(f"board acknowledged provisioning offset {response.expected_offset}")
    status = _provision_status(require_ok(transact(port, OP_PROV_COMMIT), "PROV_COMMIT"))
    if status.state != 1 or status.sha256 != hashlib.sha256(blob).digest():
        raise RecoveryError("the board's provisioning record does not match the blob sent")
    return status


def make_progress_printer() -> Callable[[int, int], None]:
    started = time.monotonic()

    def show(done: int, total: int) -> None:
        print_progress(done, total, started)
    return show


def print_progress(done: int, total: int, started: float) -> None:
    elapsed = max(time.monotonic() - started, 1e-6)
    pct = 100.0 * done / total if total else 100.0
    rate = done / elapsed / 1024
    bar = "#" * int(pct / 4)
    print(f"\r  [{bar:<25}] {pct:5.1f}%  {done}/{total} bytes  {rate:5.1f} KiB/s",
          end="" if done < total else "\n", flush=True)


# ---------------------------------------------------------------------------
# Transport
# ---------------------------------------------------------------------------

class TransportUnavailable(RuntimeError):
    pass


def open_transport(device: str, baud: int):
    """Open a serial port (context manager). Tests replace this function."""
    try:
        import serial  # type: ignore
    except ImportError as error:
        raise TransportUnavailable("pyserial is required: python3 -m pip install pyserial") from error
    return serial.Serial(device, baud, timeout=0.01, write_timeout=3)


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def _int(value: str) -> int:
    return int(value, 0)


def make_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Install a slot-A LaunchCore image through the bootloader's LCRP recovery link.")
    parser.add_argument("device", help="serial device of the recovery UART (e.g. /dev/ttyACM0)")
    parser.add_argument("image", nargs="?", type=Path, help="packaged slot-A *.launchcore.img, or a .seds package")
    parser.add_argument("--baud", type=int, default=DEFAULT_BAUD)
    parser.add_argument("--slot-base", type=_int, default=None,
                        help="refuse images whose slot_base_addr differs (e.g. 0x08010000); "
                             "the bootloader checks it again")
    parser.add_argument("--chunk-size", type=int, default=DEFAULT_CHUNK,
                        help=f"DATA payload size (multiple of {CHUNK_ALIGNMENT}, max {MAX_CHUNK})")
    parser.add_argument("--wait-for-bootloader", type=float, default=0.0, metavar="SECONDS",
                        help="poll INFO for up to SECONDS (catches the post-reset listen window)")
    parser.add_argument("--reset-command", default=None,
                        help="command run after the port is open and polling has started "
                             "(e.g. an STM32_Programmer_CLI reset); with --wait-for-bootloader")
    parser.add_argument("--info", action="store_true", help="only query INFO and print it")
    parser.add_argument("--caps", action="store_true",
                        help="print the bootloader's capabilities (LCRP revision 2)")
    parser.add_argument("--provision", type=Path, metavar="BLOB",
                        help="send this provisioning blob (launchcore_sign.py provision) after any install")
    parser.add_argument("--provision-status", action="store_true",
                        help="print the board's provisioning sequence and digest")
    parser.add_argument("--abort", action="store_true", help="send ABORT and exit")
    parser.add_argument("--reset", action="store_true",
                        help="send RESET after the operation (no-op after a successful install, "
                             "which resets by itself)")
    return parser


def main(argv: Optional[list[str]] = None) -> int:
    args = make_parser().parse_args(argv)
    if not (args.info or args.abort or args.reset or args.caps or args.provision or args.provision_status) \
            and args.image is None:
        print("error: an image is required unless --info/--caps/--provision/--provision-status/--abort/"
              "--reset is given", file=sys.stderr)
        return 2
    blob = b""
    if args.provision is not None:
        try:
            blob = args.provision.read_bytes()
        except OSError as error:
            print(f"refusing provisioning blob: {error}", file=sys.stderr)
            return 2
    image = b""
    if args.image is not None:
        try:
            image = image_bytes(args.image.read_bytes())
            header = check_image(image, args.slot_base)
        except (OSError, RecoveryError) as error:
            print(f"refusing image: {error}", file=sys.stderr)
            return 2
        print(f"image {args.image.name}: {len(image)} bytes, version {header.version}, "
              f"slot base 0x{header.slot_base_addr:08X}")

    reset_proc: Optional[subprocess.Popen] = None
    try:
        with open_transport(args.device, args.baud) as port:
            _drain(port)
            info = None
            if args.wait_for_bootloader > 0:
                ready = None
                if args.reset_command:
                    print(f"resetting target: {args.reset_command}")
                    reset_proc = subprocess.Popen(shlex.split(args.reset_command),
                                                  stdout=subprocess.DEVNULL,
                                                  stderr=subprocess.DEVNULL)
                    ready = lambda: reset_proc.poll() is not None  # noqa: E731
                else:
                    print(f"waiting up to {args.wait_for_bootloader:g} s for the bootloader "
                          "(press the board's reset button if it is running the app)...")
                info = require_ok(wait_for_bootloader(port, args.wait_for_bootloader,
                                                      ready=ready, log=print), "INFO")
                if reset_proc is not None and reset_proc.returncode:
                    print(f"warning: reset command exited {reset_proc.returncode}", file=sys.stderr)
            if args.abort:
                response = transact(port, OP_ABORT)
                print(f"ABORT status {response.status} ({STATUS_NAMES.get(response.status, '?')})")
            if args.info:
                info = info or require_ok(transact(port, OP_INFO), "INFO")
                print(f"bootloader recovery ready: expected_offset={info.expected_offset} "
                      f"slot_a_size=0x{info.slot_size:X}")
            board_caps = None
            if args.caps or blob:
                board_caps = caps(port)
                if args.caps:
                    print(board_caps.describe() if board_caps else "LCRP revision 1 bootloader (no CAPS)")
                if blob and (board_caps is None or not board_caps.provision):
                    raise RecoveryError("this bootloader does not support provisioning")
            stay = bool(blob) and board_caps is not None and board_caps.finish_stay
            if image:
                print(f"uploading {len(image)} bytes...")
                upload(port, image, args.chunk_size, make_progress_printer(), info, args.slot_base, stay=stay)
                print("image validated (CRC32, SHA-256, signature policy)" +
                      ("" if stay else "; board is rebooting into slot A"))
            if blob:
                status = provision(port, blob)
                print(f"provisioning stored and verified: {status.describe()}")
            if args.provision_status:
                print(provision_status(port).describe())
            # A plain install resets itself after FINISH; after FINISH_STAY or
            # a provisioning-only session the host resets the board.
            if (image and stay) or (not image and (args.reset or blob)):
                require_ok(transact(port, OP_RESET), "RESET")
                print("board reset")
    except TransportUnavailable as error:
        print(error, file=sys.stderr)
        return 2
    except (OSError, RecoveryError, TimeoutError, ValueError) as error:
        print(f"\nrecovery failed: {error}", file=sys.stderr)
        return 1
    finally:
        if reset_proc is not None and reset_proc.poll() is None:
            reset_proc.wait(timeout=30)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
