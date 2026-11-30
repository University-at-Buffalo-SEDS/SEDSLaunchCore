"""Every built-in BSP template packages its family's largest vector table with
the default header size and the default (fail-on-misalignment) vector check."""
from __future__ import annotations

import pathlib
import re
import struct
import subprocess
import sys

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[2]
MKIMAGE = ROOT / "tools" / "mkimage.py"
TEMPLATES = ROOT / "bootloader" / "bsp" / "templates"
sys.path.insert(0, str(ROOT))
from build import BSP_TEMPLATES  # noqa: E402

# Vector-table entries (16 system exceptions + interrupts) of the largest part
# LaunchCore targets in each family. STM32U7 is not pinned to a part yet, so it
# is checked against the largest table a 0x400 header can hold.
FAMILY_VECTORS = {"STM32G4": 118, "STM32H5": 149, "STM32H7": 166, "STM32U7": 256}


def cmake_defaults(board: str, scratch: pathlib.Path) -> tuple[str, int]:
    script = (f'include("{(ROOT / "cmake/launchcore_stm32.cmake").as_posix()}")\n'
              f'launchcore_get_stm32_cpu(cpu "{board}")\n'
              'launchcore_get_default_image_header_size(header "${cpu}")\n'
              'message(STATUS "LC ${cpu} ${header}")\n')
    path = scratch / "defaults.cmake"
    path.write_text(script)
    out = subprocess.run(["cmake", "-P", str(path)], check=True, capture_output=True, text=True)
    cpu, header = re.search(r"LC (\S+) (\S+)", out.stdout + out.stderr).groups()
    return cpu, int(header, 0)


def template_layout(board: str) -> tuple[str, list[int], int | None, int | None]:
    directory = TEMPLATES / board
    config = (directory / "board_config.h").read_text()
    family = re.search(r'LAUNCHCORE_STM32_FAMILY "(\w+)"', config).group(1)
    header = re.search(r"BOARD_IMAGE_HEADER_BYTES (0x[0-9A-Fa-f]+)u", config)
    storage = next(directory.glob("storage_*.c")).read_text()
    bases = [int(v, 16) for v in re.findall(r"\.slot_[ab]_base = (0x[0-9A-Fa-f]+)u", storage)]
    bases += [int(v, 16) for v in re.findall(r"BOARD_SLOT_[AB]_BASE (0x[0-9A-Fa-f]+)u", config)]
    lower = re.search(r"vector_ok = vector_table_addr >= (0x[0-9A-Fa-f]+)u",
                      (directory / "platform.c").read_text())
    return (family, [b for b in bases if b],
            int(header.group(1), 16) if header else None,
            int(lower.group(1), 16) if lower else None)


def payload_with_vectors(vector_table: int, count: int) -> bytes:
    handler = vector_table + count * 4 + 1
    words = [0x20010000, handler] + [handler + 4] * (count - 2)
    return struct.pack(f"<{count}I", *words) + bytes(0x100)


@pytest.mark.parametrize("board", BSP_TEMPLATES)
def test_template_default_header_fits_family_vector_table(board: str, tmp_path: pathlib.Path) -> None:
    cpu, default_header = cmake_defaults(board, tmp_path)
    family, bases, board_header, vector_lower_bound = template_layout(board)
    header = board_header or default_header
    count = FAMILY_VECTORS[family]
    assert bases, board
    for base in bases:
        vector_table = base + header
        if vector_lower_bound is not None:
            assert vector_table >= vector_lower_bound
        app = tmp_path / "app.bin"
        app.write_bytes(payload_with_vectors(vector_table, count))
        result = subprocess.run(
            [sys.executable, str(MKIMAGE), "--input", str(app), "--output", str(tmp_path / "app.img"),
             "--cpu", cpu, "--slot-base", hex(base), "--vector-table", hex(vector_table),
             "--version", "1.0.0", "--xip"],
            capture_output=True, text=True)
        assert result.returncode == 0, (board, hex(base), result.stderr)
        assert result.stderr == ""
    expected = 0x200 if family == "STM32G4" else 0x400
    assert header == expected, board
