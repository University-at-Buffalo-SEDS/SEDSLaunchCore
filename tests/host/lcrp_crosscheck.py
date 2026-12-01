#!/usr/bin/env python3
"""Drive tools/launchcore_recover.py against the C LCRP core through pipes.

The device is tests/fixtures/lcrp_pipe_device.c: recovery_lcrp.c over
stdin/stdout with the host RAM mock storage (slot A at 0x0, 4 MiB). CTest runs
this file as a script with the built device; tests/host/test_launchcore_recover.py
imports it and builds the device with the host C compiler when needed.

    lcrp_crosscheck.py <lcrp_pipe_device> <tests/fixtures/lcrp_golden.txt>
"""

from __future__ import annotations

import hashlib
import os
import select
import shutil
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path
from typing import Optional

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import launchcore_recover as lcrp  # noqa: E402

GOLDEN = ROOT / "tests" / "fixtures" / "lcrp_golden.txt"
MOCK_SLOT_A = 0x00000000
MOCK_SLOT_B = 0x00400000
MOCK_SLOT_SIZE = 0x00400000
DEVICE_SOURCES = [
    "tests/fixtures/lcrp_pipe_device.c",
    "bootloader/src/recovery_lcrp.c",
    "bootloader/src/recovery.c",
    "bootloader/src/recovery_install.c",
    "bootloader/src/crc32.c",
    "bootloader/src/image_validate.c",
    "bootloader/src/metadata.c",
    "bootloader/src/provision.c",
    "bootloader/src/provision_install.c",
    "bootloader/src/sha256.c",
    "bootloader/src/signing_auth.c",
    "bootloader/src/signing_policy.c",
    "bootloader/src/storage.c",
    "bootloader/src/storage_mock.c",
]


def load_golden(path: Path = GOLDEN) -> list[tuple[str, bytes, bytes]]:
    exchanges = []
    for line in path.read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        name, request, response = line.split()
        exchanges.append((name, bytes.fromhex(request), bytes.fromhex(response)))
    return exchanges


def build_device(out_dir: Path) -> Optional[Path]:
    """Compile the pipe device with the host C compiler; None if there is none."""
    compiler = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if compiler is None or os.name != "posix":
        return None
    out = out_dir / "lcrp_pipe_device"
    subprocess.run([compiler, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
                    "-DLAUNCHCORE_RECOVERY_LCRP=1", "-DLAUNCHCORE_STORAGE_MOCK_FALLBACK",
                    "-DLAUNCHCORE_SIGNING=0",
                    "-I", str(ROOT / "bootloader" / "include"),
                    *[str(ROOT / source) for source in DEVICE_SOURCES], "-o", str(out)],
                   check=True)
    return out


class PipeDevice:
    """Transport over a child process's stdin/stdout (read(n) times out in 10 ms)."""

    def __init__(self, executable: Path, *args: str):
        self.proc = subprocess.Popen([str(executable), *args], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.timeout = 0.01

    def write(self, data: bytes) -> int:
        self.proc.stdin.write(data)
        self.proc.stdin.flush()
        return len(data)

    def read(self, size: int = 1) -> bytes:
        fd = self.proc.stdout.fileno()
        ready, _, _ = select.select([fd], [], [], self.timeout)
        if not ready:
            return b""
        return os.read(fd, size)

    def reset_input_buffer(self) -> None:
        while self.read(4096):
            pass

    def finish(self, timeout: float = 5.0) -> tuple[int, str]:
        try:
            self.proc.stdin.close()
        except BrokenPipeError:
            pass
        code = self.proc.wait(timeout=timeout)
        return code, self.proc.stderr.read().decode()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()
        for stream in (self.proc.stdin, self.proc.stdout, self.proc.stderr):
            try:
                stream.close()
            except (BrokenPipeError, OSError):
                pass
        return False


def make_image(slot_base: int, payload_size: int = 5003, header_size: int = 0x200) -> bytes:
    """A packaged image laid out exactly as tools/mkimage.py writes it."""
    head = struct.pack("<II", 0x20010000, slot_base + header_size + 0x99)
    payload = (head + bytes((i * 31 + 7) & 0xFF for i in range(payload_size)))[:payload_size]
    fields = [lcrp.IMAGE_MAGIC, 1, header_size, len(payload), zlib.crc32(payload) & 0xFFFFFFFF,
              hashlib.sha256(payload).digest(), 1, 2, 3, 0, 1, slot_base, slot_base + header_size, 0,
              slot_base + header_size + 0x99, 1, 0, 0, bytes(64)]
    header = struct.pack("<IHHII32sIIIIIIIIIIII64s", *fields)
    header += struct.pack("<I", zlib.crc32(header) & 0xFFFFFFFF)
    return header + bytes(header_size - len(header)) + payload


def run_golden(device: Path, golden: Path = GOLDEN) -> None:
    """Replay the reference conversation; the C core must answer byte for byte."""
    exchanges = load_golden(golden)
    with PipeDevice(device) as port:
        for name, request, response in exchanges:
            opcode, offset, payload = lcrp.decode_frame(request)
            assert lcrp.encode_frame(opcode, offset, payload) == request, name
            port.write(request)
            got = lcrp._read_exact(port, len(response), deadline=_deadline(10.0))
            assert got == response, f"{name}: {got.hex()} != {response.hex()}"
        code, err = port.finish()
        assert code == 0 and "reset" in err, (code, err)


def run_upload(device: Path, chunk_size: int = 256) -> None:
    image = make_image(MOCK_SLOT_A)
    with PipeDevice(device) as port:
        seen = []
        lcrp.upload(port, image, chunk_size, progress=lambda done, total: seen.append(done),
                    slot_base=MOCK_SLOT_A)
        assert seen[-1] == len(image)
        code, err = port.finish()
        assert code == 0 and "pending_slot=0" in err, (code, err)


def run_slot_b_refused(device: Path) -> None:
    """Without a host-side --slot-base the bootloader itself refuses slot B."""
    image = make_image(MOCK_SLOT_B)
    with PipeDevice(device) as port:
        try:
            lcrp.upload(port, image)
        except lcrp.StatusError as error:
            assert error.operation == "DATA" and error.status == 2 and error.expected_offset == 0
        else:
            raise AssertionError("slot-B image was accepted")
        assert lcrp.require_ok(lcrp.transact(port, lcrp.OP_INFO), "INFO").slot_size == MOCK_SLOT_SIZE


def run_listen_window(device: Path) -> None:
    with PipeDevice(device, "--listen") as port:
        info = lcrp.wait_for_bootloader(port, seconds=5, interval=0.01)
        assert info.status == 0 and info.slot_size == MOCK_SLOT_SIZE
        lcrp.upload(port, make_image(MOCK_SLOT_A, 1000), info=info)
        code, err = port.finish()
        assert code == 0, (code, err)
    # Nobody claims the window: the device gives up and would boot normally.
    with PipeDevice(device, "--listen") as port:
        started = time.monotonic()
        assert port.proc.wait(timeout=5) == 3
        assert time.monotonic() - started >= 0.29


def unsigned_provision_blob(sequence: int, name: bytes = b"bench-01") -> bytes:
    """An unsigned provisioning blob (the pipe device is a no-sign build),
    built like tools/launchcore_signing.py build_provision()."""
    body = struct.pack("<HH", 1, len(name)) + name + bytes(-len(name) % 4)
    body += struct.pack("<HH", 2, 32) + bytes(range(32))  # TEST ONLY key bytes
    total = 64 + len(body) + 64
    header = struct.pack("<IHHIIIHH16s24s", 0x5650434C, 1, 64, total, sequence, 0, 2, 0, bytes(16), bytes(24))
    return header + body + bytes(64)


def run_revision2(device: Path) -> None:
    """CAPS, install with FINISH_STAY, provisioning (store, verify, resend,
    rollback, a signed blob accepted unchecked by the no-sign device), then
    RESET."""
    with PipeDevice(device) as port:
        caps = lcrp.caps(port)
        assert caps is not None and caps.revision == 2 and caps.signing == "no-sign"
        assert caps.slot_a_base == MOCK_SLOT_A and caps.provision and caps.finish_stay
        assert caps.key_ids == () and not caps.has_device_uid
        assert lcrp.provision_status(port).state == 0
        lcrp.upload(port, make_image(MOCK_SLOT_A, 2000), slot_base=MOCK_SLOT_A, stay=True)
        assert port.proc.poll() is None  # stayed in recovery
        blob = unsigned_provision_blob(3)
        status = lcrp.provision(port, blob)
        assert status.sequence == 3 and status.size == len(blob)
        assert lcrp.provision(port, blob).sequence == 3  # resend: idempotent
        try:
            lcrp.provision(port, unsigned_provision_blob(2))
        except lcrp.StatusError as error:
            assert error.operation == "PROV_COMMIT" and error.status == 8
        else:
            raise AssertionError("older provisioning sequence accepted")
        fake = bytearray(unsigned_provision_blob(4))
        fake[-64:] = bytes([0x5A]) * 64                  # signature bytes on an "unsigned" blob
        try:
            lcrp.provision(port, bytes(fake))
        except lcrp.StatusError as error:
            assert error.status == 7
        else:
            raise AssertionError("unsigned blob with signature bytes accepted")
        signed = bytearray(unsigned_provision_blob(4))
        struct.pack_into("<H", signed, 22, 1)            # flags: SIGNED (not checked by no-sign)
        struct.pack_into("<I", signed, 16, 0x12345678)   # key id
        signed[-64:] = bytes([0x5A]) * 64
        assert lcrp.provision(port, bytes(signed)).sequence == 4
        lcrp.require_ok(lcrp.transact(port, lcrp.OP_RESET), "RESET")
        code, err = port.finish()
        assert code == 0 and "pending_slot=0" in err, (code, err)


def _deadline(seconds: float) -> float:
    return time.monotonic() + seconds


def main(argv: list[str]) -> int:
    device = Path(argv[1])
    golden = Path(argv[2]) if len(argv) > 2 else GOLDEN
    run_golden(device, golden)
    run_upload(device)
    run_upload(device, chunk_size=48)
    run_slot_b_refused(device)
    run_listen_window(device)
    run_revision2(device)
    print("lcrp crosscheck: ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
