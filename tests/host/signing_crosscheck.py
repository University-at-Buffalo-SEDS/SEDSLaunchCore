#!/usr/bin/env python3
"""Images and bundles signed by the Python tools, checked by the bootloader's
C code (tests/fixtures/signing_verify_cli.c over signing_auth.c, signing_policy.c,
ed25519_verify.c and Monocypher).

    signing_crosscheck.py <signing_verify_cli>

CTest runs it as a script (exit 77 = skipped when `cryptography` is missing);
tests/host/test_signing_tools.py imports it and builds the CLI with the host
C compiler. Keys are throwaway keys generated in memory.
"""

from __future__ import annotations

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path
from typing import Optional

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

CLI_SOURCES = [
    "tests/fixtures/signing_verify_cli.c",
    "bootloader/src/bootloader_update.c",
    "bootloader/src/bundle.c",
    "bootloader/src/crc32.c",
    "bootloader/src/ed25519_verify.c",
    "bootloader/src/ed25519_monocypher.c",
    "bootloader/src/image_validate.c",
    "bootloader/src/metadata.c",
    "bootloader/src/sha256.c",
    "bootloader/src/signing_auth.c",
    "bootloader/src/signing_policy.c",
    "bootloader/src/storage.c",
    "bootloader/src/storage_mock.c",
    "third_party/monocypher/monocypher.c",
    "third_party/monocypher/monocypher-ed25519.c",
]


def build_cli(out_dir: Path) -> Optional[Path]:
    compiler = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if compiler is None or os.name != "posix":
        return None
    out = out_dir / "signing_verify_cli"
    subprocess.run([compiler, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-DLAUNCHCORE_SIGNING=1",
                    "-DLAUNCHCORE_STORAGE_MOCK_FALLBACK", "-I", str(ROOT / "bootloader" / "include"),
                    "-I", str(ROOT / "third_party" / "monocypher"),
                    *[str(ROOT / s) for s in CLI_SOURCES], "-o", str(out)], check=True)
    return out


class TestSigner:
    """An in-memory Ed25519 key with the Keys interface (tests only)."""

    def __init__(self):
        from cryptography.hazmat.primitives.asymmetric import ed25519
        from cryptography.hazmat.primitives import serialization
        self._key = ed25519.Ed25519PrivateKey.generate()
        self.public_key = self._key.public_key().public_bytes(serialization.Encoding.Raw,
                                                              serialization.PublicFormat.Raw)
        import launchcore_signing
        self.key_id = launchcore_signing.key_id(self.public_key)

    def sign(self, message: bytes) -> bytes:
        return self._key.sign(message)


def make_image(slot_base: int = 0x08010000, payload_size: int = 600, header_size: int = 0x200) -> bytes:
    """A packaged image laid out as tools/mkimage.py writes it (unsigned)."""
    import hashlib
    payload = bytearray((i * 13 + 5) & 0xFF for i in range(payload_size))
    struct.pack_into("<II", payload, 0, 0x20010000, slot_base + header_size + 0x101)
    import launchcore_signing as signing
    values = [signing.IMAGE_MAGIC, 1, header_size, payload_size, zlib.crc32(payload) & 0xFFFFFFFF,
              hashlib.sha256(payload).digest(), 1, 2, 3, 0, 1, slot_base, slot_base + header_size, 0,
              slot_base + header_size + 0x101, 1, 0, 0, bytes(64)]
    header = struct.pack("<IHHII32sIIIIIIIIIIII64s", *values)
    header += struct.pack("<I", zlib.crc32(header) & 0xFFFFFFFF)
    return header + bytes(header_size - len(header)) + bytes(payload)


def make_bundle(bootloader: bytes, version: int) -> bytes:
    import hashlib
    header_size = struct.calcsize("<IHHIIIII32s64sIII32s") + 4
    offset = 256
    values = (0x4C43424E, 1, header_size, offset + len(bootloader), offset, len(bootloader), version,
              zlib.crc32(bootloader) & 0xFFFFFFFF, hashlib.sha256(bootloader).digest(), bytes(64), 0, 0, 0,
              bytes(32))
    head = struct.pack("<IHHIIIII32s64sIII32s", *values)
    head += struct.pack("<I", zlib.crc32(head) & 0xFFFFFFFF)
    return head + bytes(offset - len(head)) + bootloader


def run_cli(cli: Path, kind: str, keys: list[bytes], data: bytes, tmp: Path) -> bool:
    path = tmp / f"object.{kind}"
    path.write_bytes(data)
    result = subprocess.run([str(cli), kind, ",".join(k.hex() for k in keys), str(path)],
                            capture_output=True, text=True)
    assert result.returncode in (0, 1), result.stderr
    return result.returncode == 0


def crosscheck(cli: Path) -> None:
    import launchcore_signing as signing
    good, other = TestSigner(), TestSigner()
    with tempfile.TemporaryDirectory() as tmp_name:
        tmp = Path(tmp_name)
        image = make_image()
        signed = signing.sign_image(image, good)
        assert signing.verify_image(signed, [good.public_key])
        assert run_cli(cli, "image", [good.public_key], signed, tmp)
        assert run_cli(cli, "image", [other.public_key, good.public_key], signed, tmp)
        assert not run_cli(cli, "image", [other.public_key], signed, tmp)
        assert not run_cli(cli, "image", [good.public_key], image, tmp)                      # unsigned
        assert not run_cli(cli, "image", [good.public_key], signing.mark_nosign(image), tmp)  # --no-sign
        tampered = bytearray(signed)
        tampered[100] ^= 1                                                                    # signature
        struct.pack_into("<I", tampered, 160, zlib.crc32(bytes(tampered[:160])) & 0xFFFFFFFF)
        assert not run_cli(cli, "image", [good.public_key], bytes(tampered), tmp)
        resigned = signing.sign_image(signed, other, resign=True)
        assert run_cli(cli, "image", [other.public_key], resigned, tmp)
        assert not run_cli(cli, "image", [good.public_key], resigned, tmp)

        bundle = make_bundle(b"\x5a" * 1500, 7)
        signed_bundle = signing.sign_bundle(bundle, good)
        assert signing.verify_bundle(signed_bundle, [good.public_key])
        assert run_cli(cli, "bundle", [good.public_key], signed_bundle, tmp)
        assert not run_cli(cli, "bundle", [other.public_key], signed_bundle, tmp)
        assert not run_cli(cli, "bundle", [good.public_key], bundle, tmp)                     # unsigned
        relabelled = bytearray(signed_bundle)
        struct.pack_into("<I", relabelled, 20, 9)                                              # version
        crc_at = signing.BUNDLE_HEADER.size - 4
        struct.pack_into("<I", relabelled, crc_at, zlib.crc32(bytes(relabelled[:crc_at])) & 0xFFFFFFFF)
        assert not run_cli(cli, "bundle", [good.public_key], bytes(relabelled), tmp)


def main(argv: list[str]) -> int:
    try:
        import cryptography  # noqa: F401
    except ImportError:
        print("signing_crosscheck: skipped (the 'cryptography' package is not installed)")
        return 77
    crosscheck(Path(argv[1]))
    print("signing_crosscheck: ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
