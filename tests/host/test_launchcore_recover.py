"""tools/launchcore_recover.py against an in-process fake bootloader and,
through pipes, against the C LCRP core (tests/host/lcrp_crosscheck.py)."""

from __future__ import annotations

import binascii
import os
import struct
import sys
import zlib
from pathlib import Path
from typing import Optional

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

import lcrp_crosscheck as cross  # noqa: E402
from lcrp_crosscheck import lcrp  # noqa: E402

SLOT_A = cross.MOCK_SLOT_A
SLOT_B = cross.MOCK_SLOT_B
OK, ERR_COMMAND, ERR_ARG, ERR_STORAGE, ERR_BAD_STATE, ERR_BAD_IMAGE, ERR_NO_SPACE = range(7)


class FakeBootloader:
    """In-memory transport (write/read/reset_input_buffer) speaking LCRP the
    way recovery_lcrp.c does, with a configurable write alignment."""

    def __init__(self, slot_size: int = 0x00400000, ignore_infos: int = 0,
                 noise: bytes = b"", silent: bool = False, align: int = 8,
                 slot_base: int = SLOT_A):
        self.slot_size = slot_size
        self.slot_base = slot_base
        self.align = align
        self.ignore_infos = ignore_infos
        self.noise = noise
        self.silent = silent
        self.rx = bytearray()
        self.tx = bytearray()
        self.install_active = False
        self.declared = 0
        self.expected = 0
        self.flash = bytearray()
        self.installed: Optional[bytes] = None
        self.reset_count = 0
        self.frames: list[tuple[int, int, int]] = []
        self.data_lengths: list[int] = []
        self.entered = False

    def __enter__(self):
        self.entered = True
        return self

    def __exit__(self, *exc):
        return False

    def write(self, data: bytes) -> int:
        self.rx.extend(data)
        self._process()
        return len(data)

    def read(self, n: int = 1) -> bytes:
        out = bytes(self.tx[:n])
        del self.tx[:n]
        return out

    def reset_input_buffer(self) -> None:
        self.tx.clear()

    def _respond(self, opcode: int, status: int) -> None:
        payload = struct.pack("<II", self.expected, self.slot_size)
        prefix = struct.pack("<IBBHI", lcrp.MAGIC, 1, opcode | 0x80, len(payload), status)
        crc = binascii.crc32(payload, binascii.crc32(prefix)) & 0xFFFFFFFF
        self.tx.extend(self.noise + prefix + struct.pack("<I", crc) + payload)

    def _process(self) -> None:
        while True:
            start = self.rx.find(lcrp.MAGIC_BYTES)
            if start < 0:
                del self.rx[:-3]
                return
            del self.rx[:start]
            if len(self.rx) < 16:
                return
            _, version, opcode, length, offset, crc = struct.unpack_from("<IBBHII", self.rx)
            if length > 256:
                del self.rx[:4]
                continue
            if len(self.rx) < 16 + length:
                return
            payload = bytes(self.rx[16:16 + length])
            prefix = bytes(self.rx[:12])
            del self.rx[:16 + length]
            if version != 1 or binascii.crc32(payload, binascii.crc32(prefix)) & 0xFFFFFFFF != crc:
                continue
            self.frames.append((opcode, offset, length))
            self._handle(opcode, offset, payload)

    def _handle(self, opcode: int, offset: int, payload: bytes) -> None:
        if self.silent:
            return
        if opcode == lcrp.OP_INFO and self.ignore_infos > 0:
            self.ignore_infos -= 1
            return
        status = ERR_COMMAND
        if opcode == lcrp.OP_INFO:
            status = OK if not payload else ERR_ARG
        elif opcode == lcrp.OP_BEGIN:
            self.install_active = False
            if payload:
                status = ERR_ARG
            elif offset == 0 or offset > self.slot_size:
                status = ERR_NO_SPACE
            else:
                status, self.install_active, self.declared, self.expected = OK, True, offset, 0
                self.flash = bytearray()
        elif opcode == lcrp.OP_DATA:
            n = len(payload)
            final = offset + n == self.declared
            if (not self.install_active or offset != self.expected or n == 0 or
                    offset % self.align or offset + n > self.declared or (not final and n % self.align)):
                status = ERR_BAD_STATE
            elif offset == 0 and n >= 72 and struct.unpack_from("<I", payload, 68)[0] != self.slot_base:
                status = ERR_ARG
            else:
                self.data_lengths.append(n)
                self.flash.extend(payload)
                self.expected += n
                status = OK
        elif opcode == lcrp.OP_FINISH:
            if not self.install_active or self.expected != self.declared:
                status = ERR_BAD_STATE
            else:
                status = OK if self._valid(bytes(self.flash)) else ERR_BAD_IMAGE
                self.install_active = False
                if status == OK:
                    self.installed = bytes(self.flash)
                    self.reset_count += 1
        elif opcode == lcrp.OP_ABORT:
            status = OK if self.install_active and not payload else ERR_BAD_STATE
            self.install_active = False
        elif opcode == lcrp.OP_RESET:
            status = OK
            self.reset_count += 1
        self._respond(opcode, status)

    def _valid(self, image: bytes) -> bool:
        fields = lcrp.IMAGE_HEADER.unpack_from(image)
        header_size, size, crc, slot = fields[2], fields[3], fields[4], fields[11]
        return slot == self.slot_base and zlib.crc32(image[header_size:header_size + size]) & 0xFFFFFFFF == crc


# ---------------------------------------------------------------------------
# Framing
# ---------------------------------------------------------------------------

def test_encoder_matches_reference_requests():
    for name, request, _ in cross.load_golden():
        opcode, offset, payload = lcrp.decode_frame(request)
        assert lcrp.encode_frame(opcode, offset, payload) == request, name


def test_reference_responses_decode():
    exchanges = {name: (request, response) for name, request, response in cross.load_golden()}
    opcode, status, body = lcrp.decode_frame(exchanges["data_0_64"][1])
    assert (opcode, status) == (lcrp.OP_DATA | lcrp.RESPONSE, 0)
    assert lcrp.RESPONSE_PAYLOAD.unpack(body) == (0x40, 0x400000)
    opcode, status, _ = lcrp.decode_frame(exchanges["begin_empty"][1])
    assert (opcode, status) == (lcrp.OP_BEGIN | lcrp.RESPONSE, ERR_NO_SPACE)


def test_encode_layout_and_crc():
    frame = lcrp.encode_frame(lcrp.OP_DATA, 0x100, b"\x01\x02\x03")
    magic, version, opcode, length, offset, crc = struct.unpack_from("<IBBHII", frame)
    assert (magic, version, opcode, length, offset) == (0x5052434C, 1, 3, 3, 0x100)
    assert frame[:4] == b"LCRP"
    assert crc == binascii.crc32(frame[:12] + b"\x01\x02\x03") & 0xFFFFFFFF
    assert frame[16:] == b"\x01\x02\x03"


def test_round_trip():
    for opcode, offset, payload in ((1, 0, b""), (3, 4096, bytes(range(256))), (0x84, 5, b"x" * 8)):
        assert lcrp.decode_frame(lcrp.encode_frame(opcode, offset, payload)) == (opcode, offset, payload)


def test_decode_rejects_corruption():
    frame = bytearray(lcrp.encode_frame(lcrp.OP_DATA, 0, b"abcd"))
    frame[-1] ^= 1
    with pytest.raises(lcrp.RecoveryError, match="CRC"):
        lcrp.decode_frame(bytes(frame))
    with pytest.raises(lcrp.RecoveryError, match="magic"):
        lcrp.decode_frame(b"\0" * 16)
    with pytest.raises(lcrp.RecoveryError, match="length"):
        lcrp.decode_frame(lcrp.encode_frame(1, 0, b"ab")[:-1])
    with pytest.raises(lcrp.RecoveryError, match="version"):
        bad = bytearray(lcrp.encode_frame(1))
        bad[4] = 2
        lcrp.decode_frame(bytes(bad))


def test_transact_skips_noise_and_stale_responses():
    port = FakeBootloader(noise=b"app log line\r\n\x4c\x52")
    port.tx.extend(b"garbage")
    port._respond(lcrp.OP_INFO, 0)  # stale INFO answer queued before RESET
    response = lcrp.transact(port, lcrp.OP_RESET, timeout=1.0)
    assert response.status == 0
    assert port.reset_count == 1


def test_transact_times_out_on_silence():
    with pytest.raises(TimeoutError, match="timed out"):
        lcrp.transact(FakeBootloader(silent=True), lcrp.OP_RESET, timeout=0.05)


# ---------------------------------------------------------------------------
# Upload against the fake
# ---------------------------------------------------------------------------

def image(slot: int = SLOT_A, size: int = 3001) -> bytes:
    return cross.make_image(slot, size)


def test_upload_installs_image_with_alignment_rule():
    data = image(size=5003)  # final chunk not a multiple of 16
    port = FakeBootloader(align=16)
    seen = []
    lcrp.upload(port, data, progress=lambda done, total: seen.append((done, total)))
    assert port.installed == data
    assert port.reset_count == 1
    assert all(n <= 256 for n in port.data_lengths)
    assert all(n % 16 == 0 for n in port.data_lengths[:-1])
    assert port.data_lengths[-1] % 16 != 0
    assert all(off % 16 == 0 for op, off, _ in port.frames if op == lcrp.OP_DATA)
    assert seen[-1] == (len(data), len(data))
    ops = [op for op, _, _ in port.frames]
    assert ops[:2] == [lcrp.OP_INFO, lcrp.OP_BEGIN]
    assert ops[-1] == lcrp.OP_FINISH
    assert port.frames[1][1] == len(data)  # BEGIN offset = image size


def test_small_chunks():
    data = image(size=777)
    port = FakeBootloader()
    lcrp.upload(port, data, chunk_size=48)
    assert port.installed == data
    assert max(port.data_lengths) == 48


@pytest.mark.parametrize("bad", [0, 100, 272, 512])
def test_chunk_size_validation(bad):
    with pytest.raises(ValueError):
        lcrp.upload(FakeBootloader(), image(), chunk_size=bad)


def test_host_slot_base_check_refuses_without_sending():
    port = FakeBootloader()
    with pytest.raises(lcrp.RecoveryError, match="slot-A"):
        lcrp.upload(port, image(slot=SLOT_B), slot_base=SLOT_A)
    assert port.frames == []


def test_bootloader_refuses_slot_b_and_upload_aborts():
    port = FakeBootloader()
    with pytest.raises(lcrp.StatusError) as error:
        lcrp.upload(port, image(slot=SLOT_B))
    assert error.value.status == ERR_ARG and error.value.operation == "DATA"
    assert port.frames[-1][0] == lcrp.OP_ABORT


def test_refuses_corrupt_image():
    data = bytearray(image())
    data[-1] ^= 0xFF
    with pytest.raises(lcrp.RecoveryError, match="CRC32"):
        lcrp.check_image(bytes(data))
    with pytest.raises(lcrp.RecoveryError, match="not a LaunchCore image"):
        lcrp.check_image(b"\0" * 1024)
    with pytest.raises(lcrp.RecoveryError, match="too short"):
        lcrp.check_image(b"\0" * 16)


def test_image_too_large_for_slot():
    port = FakeBootloader(slot_size=1024)
    with pytest.raises(lcrp.RecoveryError, match="slot holds"):
        lcrp.upload(port, image())


def test_status_error_aborts():
    port = FakeBootloader()
    original = port._handle

    def failing(opcode, offset, payload):
        if opcode == lcrp.OP_DATA and offset == 512:
            port._respond(opcode, ERR_STORAGE)
            return
        original(opcode, offset, payload)
    port._handle = failing
    with pytest.raises(lcrp.StatusError) as error:
        lcrp.upload(port, image())
    assert error.value.status == ERR_STORAGE
    assert "storage" in str(error.value)
    assert port.frames[-1][0] == lcrp.OP_ABORT
    assert port.installed is None


def test_wait_for_bootloader_catches_window():
    port = FakeBootloader(ignore_infos=7)
    info = lcrp.wait_for_bootloader(port, seconds=5, interval=0.005)
    assert info.status == 0 and info.slot_size == 0x00400000
    assert port.tx == bytearray()  # queued answers drained
    data = image()
    lcrp.upload(port, data, info=info)
    assert port.installed == data


def test_wait_for_bootloader_honours_ready():
    port = FakeBootloader()
    calls = {"n": 0}

    def ready():
        calls["n"] += 1
        return calls["n"] > 5
    lcrp.wait_for_bootloader(port, seconds=5, interval=0.005, ready=ready)
    assert len([f for f in port.frames if f[0] == lcrp.OP_INFO]) >= 6


def test_wait_for_bootloader_times_out():
    with pytest.raises(TimeoutError, match="did not answer"):
        lcrp.wait_for_bootloader(FakeBootloader(silent=True), seconds=0.2, interval=0.01)


# ---------------------------------------------------------------------------
# CLI (transport replaced; pyserial is never imported)
# ---------------------------------------------------------------------------

@pytest.fixture
def fake_port(monkeypatch):
    port = FakeBootloader()
    opened = []

    def open_transport(device, baud):
        opened.append((device, baud))
        return port
    monkeypatch.setattr(lcrp, "open_transport", open_transport)
    port.opened = opened
    return port


def test_cli_installs_image(tmp_path, fake_port, capsys):
    path = tmp_path / "app.slotA.launchcore.img"
    data = image()
    path.write_bytes(data)
    assert lcrp.main(["/dev/fake", str(path), "--slot-base", "0x0", "--baud", "230400"]) == 0
    assert fake_port.opened == [("/dev/fake", 230400)]
    assert fake_port.installed == data
    assert "rebooting" in capsys.readouterr().out


def test_cli_refuses_slot_b_before_opening_port(tmp_path, fake_port, capsys):
    path = tmp_path / "b.img"
    path.write_bytes(image(slot=SLOT_B))
    assert lcrp.main(["/dev/fake", str(path), "--slot-base", hex(SLOT_A)]) == 2
    assert "slot-A" in capsys.readouterr().err
    assert fake_port.opened == []


def test_cli_info_and_reset(fake_port, capsys):
    assert lcrp.main(["/dev/fake", "--info", "--reset"]) == 0
    assert "slot_a_size=0x400000" in capsys.readouterr().out
    assert fake_port.reset_count == 1


def test_cli_requires_image_or_action(capsys):
    assert lcrp.main(["/dev/fake"]) == 2


def test_cli_reports_device_failure(tmp_path, fake_port, capsys):
    fake_port.slot_size = 16
    path = tmp_path / "a.img"
    path.write_bytes(image())
    assert lcrp.main(["/dev/fake", str(path)]) == 1
    assert "slot holds" in capsys.readouterr().err


def test_pyserial_is_not_imported_at_module_load():
    import subprocess
    code = ("import sys; sys.path.insert(0, 'tools'); import launchcore_recover; "
            "assert 'serial' not in sys.modules")
    subprocess.run([sys.executable, "-c", code], cwd=cross.ROOT, check=True)


# ---------------------------------------------------------------------------
# Python host tool <-> C protocol core
# ---------------------------------------------------------------------------

@pytest.fixture(scope="module")
def device():
    prebuilt = os.environ.get("LCRP_PIPE_DEVICE")
    if prebuilt:
        return Path(prebuilt)
    out_dir = cross.ROOT / "build" / "pytest-lcrp"  # build/ is gitignored
    out_dir.mkdir(parents=True, exist_ok=True)
    built = cross.build_device(out_dir)
    if built is None:
        pytest.skip("no host C compiler / POSIX pipes")
    return built


def test_c_core_answers_reference_conversation(device):
    cross.run_golden(device)


@pytest.mark.parametrize("chunk", [256, 48, 16])
def test_c_core_installs_image_from_host_tool(device, chunk):
    cross.run_upload(device, chunk)


def test_c_core_refuses_slot_b(device):
    cross.run_slot_b_refused(device)


def test_c_core_listen_window(device):
    cross.run_listen_window(device)


def test_c_core_revision2_caps_finish_stay_and_provisioning(device):
    cross.run_revision2(device)


class _RevisionOne:
    """Answers every request like a revision-1 bootloader answers an unknown opcode."""

    def __init__(self):
        self.out = b""

    def write(self, data: bytes) -> int:
        opcode, _, _ = lcrp.decode_frame(data)
        prefix = struct.pack("<IBBHI", lcrp.MAGIC, 1, opcode | 0x80, 8, 1)
        payload = struct.pack("<II", 0, 0x400000)
        self.out += prefix + struct.pack("<I", lcrp.frame_crc(prefix, payload)) + payload
        return len(data)

    def read(self, size: int = 1) -> bytes:
        data, self.out = self.out[:size], self.out[size:]
        return data


def test_caps_on_revision_one_bootloader_is_none():
    assert lcrp.caps(_RevisionOne()) is None

