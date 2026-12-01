"""Signed LaunchCore objects: application images, bootloader bundles and
provisioning blobs (stdlib only; signing takes a launchcore_keyfile.Keys or
any object with sign(message) -> 64 bytes and key_id).

Messages (see bootloader/include/launchcore/signing.h):

    image       "LCSIG-IMAGE-V1" (16 bytes, NUL padded) || header[0:96]
    bootloader  "LCSIG-BOOT-V1"  || SHA-256(bootloader) || u32 version || u32 size
    provision   "LCSIG-PROV-V1"  || blob[0:total_size - 64]
"""

from __future__ import annotations

import hashlib
import struct
import zlib
from dataclasses import dataclass
from typing import Iterable, Optional, Protocol

DOMAIN_SIZE = 16
DOMAIN_IMAGE = b"LCSIG-IMAGE-V1".ljust(DOMAIN_SIZE, b"\0")
DOMAIN_BOOTLOADER = b"LCSIG-BOOT-V1".ljust(DOMAIN_SIZE, b"\0")
DOMAIN_PROVISION = b"LCSIG-PROV-V1".ljust(DOMAIN_SIZE, b"\0")
SIGNATURE_SIZE = 64

# launchcore_image_header_t
IMAGE_MAGIC = 0x4C43494D
IMAGE_HEADER = struct.Struct("<IHHII32sIIIIIIIIIIII64sI")
IMAGE_FIELDS = (
    "magic", "header_version", "header_size", "image_size", "image_crc32", "image_sha256",
    "version_major", "version_minor", "version_patch", "version_build", "image_flags",
    "slot_base_addr", "vector_table_addr", "load_addr", "entry_addr", "min_bootloader_version",
    "signature_key_id", "reserved1", "signature", "header_crc32",
)
IMAGE_SIGNED_HEADER_SIZE = 96
IMAGE_SIGNATURE_OFFSET = 96
IMAGE_CRC_OFFSET = IMAGE_HEADER.size - 4
FLAG_XIP = 1 << 0
FLAG_COPY_RAM = 1 << 1
FLAG_SIGNED = 1 << 2
FLAG_NOSIGN = 1 << 5

# launchcore_bundle_header_t
BUNDLE_MAGIC = 0x4C43424E
BUNDLE_VERSION = 1
BUNDLE_HEADER = struct.Struct("<IHHIIIII32s64sIII32sI")
BUNDLE_FIELDS = (
    "magic", "version", "header_size", "total_size", "bootloader_offset", "bootloader_size",
    "bootloader_version", "bootloader_crc32", "bootloader_sha256", "bootloader_signature",
    "bootloader_signature_size", "app_offset", "app_size", "app_sha256", "header_crc32",
)
BUNDLE_SIGNATURE_OFFSET = struct.calcsize("<IHHIIIII32s")
BUNDLE_SIGNATURE_SIZE_OFFSET = BUNDLE_SIGNATURE_OFFSET + 64

# Provisioning blob (bootloader/include/launchcore/provision.h)
PROVISION_MAGIC = 0x5650434C  # "LCPV"
PROVISION_VERSION = 1
PROVISION_HEADER = struct.Struct("<IHHIIIHH16s24s")
PROVISION_HEADER_SIZE = 64
PROVISION_FLAG_SIGNED = 1 << 0
PROVISION_MAX_SIZE = 1024  # LAUNCHCORE_PROVISION_MAX_SIZE default
TAGS = {
    "device-name": 0x0001,   # UTF-8
    "e2e-key": 0x0002,       # 32 bytes
    "e2e-key-id": 0x0003,    # u32 little endian
    "board-config": 0x0004,  # opaque
    "vehicle-id": 0x0005,    # UTF-8
}
assert PROVISION_HEADER.size == PROVISION_HEADER_SIZE


class SigningError(RuntimeError):
    pass


class Signer(Protocol):
    key_id: int

    def sign(self, message: bytes) -> bytes: ...


# ---------------------------------------------------------------------------
# Images
# ---------------------------------------------------------------------------

@dataclass
class Image:
    fields: dict
    data: bytes

    @property
    def signed(self) -> bool:
        return bool(self.fields["image_flags"] & FLAG_SIGNED)

    @property
    def nosign(self) -> bool:
        return bool(self.fields["image_flags"] & FLAG_NOSIGN)

    def describe(self) -> str:
        if self.signed:
            return f"signed (key id 0x{self.fields['signature_key_id']:08x})"
        if self.nosign:
            return "UNSIGNED (--no-sign: no-sign bench bootloaders only)"
        return "UNSIGNED (not yet signed)"


def parse_image(data: bytes) -> Image:
    if len(data) < IMAGE_HEADER.size:
        raise SigningError("too short for a LaunchCore image header")
    fields = dict(zip(IMAGE_FIELDS, IMAGE_HEADER.unpack_from(data)))
    if fields["magic"] != IMAGE_MAGIC:
        raise SigningError("not a LaunchCore image")
    if zlib.crc32(data[:IMAGE_CRC_OFFSET]) & 0xFFFFFFFF != fields["header_crc32"]:
        raise SigningError("image header CRC mismatch")
    if fields["header_size"] < IMAGE_HEADER.size or fields["header_size"] + fields["image_size"] != len(data):
        raise SigningError("image length does not match its header")
    payload = data[fields["header_size"]:]
    if zlib.crc32(payload) & 0xFFFFFFFF != fields["image_crc32"]:
        raise SigningError("image payload CRC32 mismatch")
    if hashlib.sha256(payload).digest() != fields["image_sha256"]:
        raise SigningError("image payload SHA-256 mismatch")
    return Image(fields, bytes(data))


def image_message(header96: bytes) -> bytes:
    assert len(header96) == IMAGE_SIGNED_HEADER_SIZE
    return DOMAIN_IMAGE + header96


def _with_crc(header: bytearray) -> bytearray:
    struct.pack_into("<I", header, IMAGE_CRC_OFFSET, zlib.crc32(bytes(header[:IMAGE_CRC_OFFSET])) & 0xFFFFFFFF)
    return header


def sign_image(data: bytes, signer: Signer, resign: bool = False) -> bytes:
    """Return the image with FLAG_SIGNED, signature_key_id and the signature set."""
    image = parse_image(data)
    if image.signed and not resign:
        raise SigningError(f"image is already {image.describe()}; pass --resign to replace the signature")
    out = bytearray(data)
    flags = (image.fields["image_flags"] | FLAG_SIGNED) & ~FLAG_NOSIGN
    struct.pack_into("<I", out, 64, flags)                      # image_flags
    struct.pack_into("<I", out, 88, signer.key_id)              # signature_key_id
    signature = signer.sign(image_message(bytes(out[:IMAGE_SIGNED_HEADER_SIZE])))
    if len(signature) != SIGNATURE_SIZE:
        raise SigningError("signer returned a malformed signature")
    out[IMAGE_SIGNATURE_OFFSET:IMAGE_SIGNATURE_OFFSET + SIGNATURE_SIZE] = signature
    header = _with_crc(bytearray(out[:IMAGE_HEADER.size]))
    out[:IMAGE_HEADER.size] = header
    return bytes(out)


def mark_nosign(data: bytes) -> bytes:
    """Label an unsigned image for no-sign bench bootloaders."""
    image = parse_image(data)
    if image.signed:
        raise SigningError("image is signed; a signed image cannot be marked --no-sign")
    out = bytearray(data)
    struct.pack_into("<I", out, 64, image.fields["image_flags"] | FLAG_NOSIGN)
    out[:IMAGE_HEADER.size] = _with_crc(bytearray(out[:IMAGE_HEADER.size]))
    return bytes(out)


def verify_image(data: bytes, public_keys: Iterable[bytes]) -> bool:
    """The signing bootloader's rule (signature only; parse_image checks the rest)."""
    image = parse_image(data)
    if not image.signed or image.nosign or image.fields["signature_key_id"] == 0:
        return False
    message = image_message(data[:IMAGE_SIGNED_HEADER_SIZE])
    for public in public_keys:
        if key_id(public) == image.fields["signature_key_id"] and verify(public, image.fields["signature"], message):
            return True
    return False


# ---------------------------------------------------------------------------
# Bootloader bundles
# ---------------------------------------------------------------------------

def bootloader_message(sha256: bytes, version: int, size: int) -> bytes:
    return DOMAIN_BOOTLOADER + sha256 + struct.pack("<II", version, size)


def parse_bundle(data: bytes) -> tuple[dict, bytes]:
    if len(data) < BUNDLE_HEADER.size:
        raise SigningError("bundle is shorter than its header")
    header = dict(zip(BUNDLE_FIELDS, BUNDLE_HEADER.unpack_from(data)))
    if header["magic"] != BUNDLE_MAGIC or header["version"] != BUNDLE_VERSION:
        raise SigningError("not a LaunchCore bundle")
    if zlib.crc32(data[:BUNDLE_HEADER.size - 4]) & 0xFFFFFFFF != header["header_crc32"]:
        raise SigningError("bundle header CRC mismatch")
    start, size = header["bootloader_offset"], header["bootloader_size"]
    bootloader = data[start:start + size]
    if size and (len(bootloader) != size or hashlib.sha256(bootloader).digest() != header["bootloader_sha256"]
                 or zlib.crc32(bootloader) & 0xFFFFFFFF != header["bootloader_crc32"]):
        raise SigningError("bundle bootloader does not match its header")
    return header, bootloader


def sign_bundle(data: bytes, signer: Signer, resign: bool = False) -> bytes:
    header, bootloader = parse_bundle(data)
    if not bootloader:
        raise SigningError("bundle carries no bootloader to sign")
    if header["bootloader_signature_size"] and not resign:
        raise SigningError("bundle bootloader is already signed; pass --resign to replace it")
    signature = signer.sign(bootloader_message(header["bootloader_sha256"], header["bootloader_version"],
                                               header["bootloader_size"]))
    out = bytearray(data)
    out[BUNDLE_SIGNATURE_OFFSET:BUNDLE_SIGNATURE_OFFSET + 64] = signature
    struct.pack_into("<I", out, BUNDLE_SIGNATURE_SIZE_OFFSET, SIGNATURE_SIZE)
    struct.pack_into("<I", out, BUNDLE_HEADER.size - 4, zlib.crc32(bytes(out[:BUNDLE_HEADER.size - 4])) & 0xFFFFFFFF)
    return bytes(out)


def verify_bundle(data: bytes, public_keys: Iterable[bytes]) -> bool:
    header, bootloader = parse_bundle(data)
    if not bootloader or header["bootloader_signature_size"] != SIGNATURE_SIZE:
        return False
    message = bootloader_message(header["bootloader_sha256"], header["bootloader_version"], header["bootloader_size"])
    return any(verify(public, header["bootloader_signature"], message) for public in public_keys)


# ---------------------------------------------------------------------------
# Provisioning blobs
# ---------------------------------------------------------------------------

def parse_tag(name: str) -> int:
    if name in TAGS:
        return TAGS[name]
    value = int(name, 0)
    if not 1 <= value <= 0xFFFE:
        raise SigningError(f"provisioning tag {name!r} out of range")
    return value


def build_provision(entries: list[tuple[int, bytes]], sequence: int, device_uid: Optional[bytes] = None,
                    signer: Optional[Signer] = None, max_size: int = PROVISION_MAX_SIZE) -> bytes:
    """A provisioning blob: signed by `signer`, or unsigned (no-sign bootloaders)."""
    if not 1 <= sequence <= 0xFFFFFFFF:
        raise SigningError("provisioning sequence must be 1..2^32-1")
    uid = bytes(16) if device_uid is None else device_uid
    if len(uid) > 16:
        raise SigningError("device UID is at most 16 bytes (a 96-bit UID is zero padded)")
    uid = uid.ljust(16, b"\0")
    seen = set()
    body = bytearray()
    for tag, value in entries:
        if not 1 <= tag <= 0xFFFE or tag in seen:
            raise SigningError(f"provisioning tag 0x{tag:04x} invalid or repeated")
        if len(value) > 0xFFFF:
            raise SigningError("provisioning entry too large")
        seen.add(tag)
        body += struct.pack("<HH", tag, len(value)) + value
        body += bytes(-len(body) % 4)
    total = PROVISION_HEADER_SIZE + len(body) + SIGNATURE_SIZE
    if total > max_size:
        raise SigningError(f"provisioning blob is {total} bytes; the bootloader accepts {max_size}")
    flags = PROVISION_FLAG_SIGNED if signer is not None else 0
    header = PROVISION_HEADER.pack(PROVISION_MAGIC, PROVISION_VERSION, PROVISION_HEADER_SIZE, total, sequence,
                                   signer.key_id if signer is not None else 0, len(entries), flags, uid, bytes(24))
    unsigned = header + bytes(body)
    signature = signer.sign(DOMAIN_PROVISION + unsigned) if signer is not None else bytes(SIGNATURE_SIZE)
    return unsigned + signature


def parse_provision(blob: bytes) -> dict:
    if len(blob) < PROVISION_HEADER_SIZE + SIGNATURE_SIZE:
        raise SigningError("provisioning blob too short")
    (magic, version, header_size, total, sequence, kid, count, flags, uid, _) = PROVISION_HEADER.unpack_from(blob)
    if magic != PROVISION_MAGIC or version != PROVISION_VERSION or header_size != PROVISION_HEADER_SIZE:
        raise SigningError("not a provisioning blob")
    if total != len(blob):
        raise SigningError("provisioning blob length mismatch")
    entries = []
    offset = PROVISION_HEADER_SIZE
    end = total - SIGNATURE_SIZE
    for _ in range(count):
        if offset + 4 > end:
            raise SigningError("provisioning entries overrun")
        tag, length = struct.unpack_from("<HH", blob, offset)
        offset += 4
        if offset + length > end:
            raise SigningError("provisioning entries overrun")
        entries.append((tag, blob[offset:offset + length]))
        offset += length + (-length % 4)
    if offset != end:
        raise SigningError("provisioning entries do not end at the signature")
    return {"sequence": sequence, "key_id": kid, "flags": flags, "device_uid": uid, "entries": entries,
            "signature": blob[end:]}


def provision_digest(blob: bytes) -> bytes:
    """What the bootloader reports for a stored record (PROV_STATUS): SHA-256
    of the whole blob, signature included. It does not reveal the secrets."""
    return hashlib.sha256(blob).digest()


# ---------------------------------------------------------------------------
# Ed25519 helpers
# ---------------------------------------------------------------------------

def key_id(public_key: bytes) -> int:
    return int.from_bytes(hashlib.sha256(public_key).digest()[:4], "little")


def verify(public_key: bytes, signature: bytes, message: bytes) -> bool:
    try:
        from cryptography.hazmat.primitives.asymmetric import ed25519
        from cryptography.exceptions import InvalidSignature
    except ImportError as error:
        raise SigningError("signature checks need the 'cryptography' package") from error
    try:
        ed25519.Ed25519PublicKey.from_public_bytes(public_key).verify(signature, message)
        return True
    except (InvalidSignature, ValueError):
        return False
