"""Header-size defaults and vector-table alignment checks in mkimage.py."""
import pathlib
import struct
import subprocess
import sys

MKIMAGE = pathlib.Path(__file__).resolve().parents[2] / "tools" / "mkimage.py"


def payload_with_vectors(vector_table: int, count: int, code_bytes: int = 0x800) -> bytes:
    """A vector table of `count` entries whose handlers point into the payload."""
    table_bytes = count * 4
    handler = vector_table + table_bytes + 1  # Thumb address just after the table
    words = [0x20020000, handler] + [handler + 4] * (count - 2)
    words[7:11] = [0, 0, 0, 0]  # reserved system vectors
    return struct.pack(f"<{count}I", *words) + bytes(code_bytes)


def mkimage(tmp_path: pathlib.Path, payload: bytes, *args: str) -> subprocess.CompletedProcess:
    app = tmp_path / "app.bin"
    app.write_bytes(payload)
    return subprocess.run(
        [sys.executable, str(MKIMAGE), "--input", str(app), "--output", str(tmp_path / "app.img"),
         "--version", "1.2.3", "--xip", *args],
        capture_output=True, text=True)


def header_size_of(image: bytes) -> int:
    return struct.unpack_from("<H", image, 6)[0]


def test_default_invocation_is_unchanged_and_quiet(tmp_path: pathlib.Path) -> None:
    payload = payload_with_vectors(0x08004200, 118)  # STM32G4-sized table
    plain = mkimage(tmp_path, payload, "--slot-base", "0x08004000", "--vector-table", "0x08004200")
    assert plain.returncode == 0, plain.stderr
    assert plain.stderr == ""
    first = (tmp_path / "app.img").read_bytes()
    explicit = mkimage(tmp_path, payload, "--slot-base", "0x08004000", "--vector-table", "0x08004200",
                       "--header-size", "0x200", "--vector-alignment", "0x200")
    assert explicit.returncode == 0
    assert (tmp_path / "app.img").read_bytes() == first
    assert header_size_of(first) == 0x200
    assert first[0x200:] == payload


def test_cortex_m7_defaults_to_a_0x400_header(tmp_path: pathlib.Path) -> None:
    payload = payload_with_vectors(0x90040400, 166)
    result = mkimage(tmp_path, payload, "--cpu", "cortex-m7",
                     "--slot-base", "0x90040000", "--vector-table", "0x90040400")
    assert result.returncode == 0, result.stderr
    assert result.stderr == ""
    image = (tmp_path / "app.img").read_bytes()
    assert header_size_of(image) == 0x400
    assert image[0x400:] == payload
    # The old default no longer lines up with the payload for this core.
    wrong = mkimage(tmp_path, payload, "--cpu", "cortex-m7",
                    "--slot-base", "0x90040000", "--vector-table", "0x90040200")
    assert wrong.returncode != 0


def test_other_cores_keep_the_0x200_default(tmp_path: pathlib.Path) -> None:
    payload = payload_with_vectors(0x08004200, 118)
    result = mkimage(tmp_path, payload, "--cpu", "cortex-m4",
                     "--slot-base", "0x08004000", "--vector-table", "0x08004200")
    assert result.returncode == 0, result.stderr
    assert header_size_of((tmp_path / "app.img").read_bytes()) == 0x200


def test_explicit_vector_count_rejects_misaligned_table(tmp_path: pathlib.Path) -> None:
    payload = payload_with_vectors(0x90040200, 166)
    result = mkimage(tmp_path, payload, "--slot-base", "0x90040000",
                     "--vector-table", "0x90040200", "--vector-count", "166")
    assert result.returncode != 0
    assert "0x400" in result.stderr
    ok = mkimage(tmp_path, payload_with_vectors(0x90040400, 166), "--slot-base", "0x90040000",
                 "--vector-table", "0x90040400", "--header-size", "0x400", "--vector-count", "166")
    assert ok.returncode == 0, ok.stderr
    small = mkimage(tmp_path, payload, "--slot-base", "0x90040000",
                    "--vector-table", "0x90040200", "--vector-count", "128")
    assert small.returncode == 0, small.stderr


def test_detected_large_table_warns_or_fails_on_request(tmp_path: pathlib.Path) -> None:
    payload = payload_with_vectors(0x90040200, 166)
    common = ("--slot-base", "0x90040000", "--vector-table", "0x90040200")
    warned = mkimage(tmp_path, payload, *common)
    assert warned.returncode == 0
    assert "166 entries" in warned.stderr and "0x400" in warned.stderr
    failed = mkimage(tmp_path, payload, *common, "--check-vectors", "error")
    assert failed.returncode != 0
    assert "166 entries" in failed.stderr
    quiet = mkimage(tmp_path, payload, *common, "--check-vectors", "off")
    assert quiet.returncode == 0 and quiet.stderr == ""


def test_detection_ignores_payloads_without_a_recognisable_table(tmp_path: pathlib.Path) -> None:
    # Reset vector outside the payload: nothing to infer, nothing to report.
    result = mkimage(tmp_path, b"\x00\x20\x00\x20\x05\x01\x00\x90payload",
                     "--slot-base", "0x90000000", "--vector-table", "0x90000200",
                     "--check-vectors", "error")
    assert result.returncode == 0, result.stderr


def test_vector_count_must_be_sane(tmp_path: pathlib.Path) -> None:
    result = mkimage(tmp_path, payload_with_vectors(0x90040200, 32), "--slot-base", "0x90040000",
                     "--vector-table", "0x90040200", "--vector-count", "1000")
    assert result.returncode != 0
