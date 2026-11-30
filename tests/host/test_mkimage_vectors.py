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
    if count > 11:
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


def test_detected_large_table_fails_by_default(tmp_path: pathlib.Path) -> None:
    payload = payload_with_vectors(0x90040200, 166)
    common = ("--slot-base", "0x90040000", "--vector-table", "0x90040200")
    failed = mkimage(tmp_path, payload, *common)
    assert failed.returncode != 0
    assert "166 vectors" in failed.stderr and "0x400" in failed.stderr
    assert "--check-vectors warn|off" in failed.stderr
    assert not (tmp_path / "app.img").exists()
    explicit = mkimage(tmp_path, payload, *common, "--check-vectors", "error")
    assert explicit.returncode != 0
    warned = mkimage(tmp_path, payload, *common, "--check-vectors", "warn")
    assert warned.returncode == 0
    assert "warning" in warned.stderr and "166 vectors" in warned.stderr
    quiet = mkimage(tmp_path, payload, *common, "--check-vectors", "off")
    assert quiet.returncode == 0 and quiet.stderr == ""


def test_m33_parts_need_0x400_and_get_it_by_default(tmp_path: pathlib.Path) -> None:
    # STM32H523 (149 entries) and STM32U585 (142 entries) behind a 0x200 header.
    for count in (149, 142):
        payload = payload_with_vectors(0x08008200, count)
        bad = mkimage(tmp_path, payload, "--slot-base", "0x08008000", "--vector-table", "0x08008200")
        assert bad.returncode != 0, count
        assert f"{count} vectors" in bad.stderr
        good = mkimage(tmp_path, payload_with_vectors(0x08008400, count), "--cpu", "cortex-m33",
                       "--slot-base", "0x08008000", "--vector-table", "0x08008400")
        assert good.returncode == 0, good.stderr
        assert good.stderr == ""
        assert header_size_of((tmp_path / "app.img").read_bytes()) == 0x400
    # --cpu cortex-m33 alone now implies the 0x400 header and alignment.
    wrong = mkimage(tmp_path, payload_with_vectors(0x08008200, 149), "--cpu", "cortex-m33",
                    "--slot-base", "0x08008000", "--vector-table", "0x08008200")
    assert wrong.returncode != 0
    # A small-table M33 part keeps 0x200 by saying so explicitly.
    small = mkimage(tmp_path, payload_with_vectors(0x08008200, 125), "--cpu", "cortex-m33",
                    "--slot-base", "0x08008000", "--vector-table", "0x08008200",
                    "--header-size", "0x200", "--vector-alignment", "0x200")
    assert small.returncode == 0, small.stderr


def test_explicit_vector_count_honours_check_policy(tmp_path: pathlib.Path) -> None:
    payload = payload_with_vectors(0x90040200, 2)
    common = ("--slot-base", "0x90040000", "--vector-table", "0x90040200", "--vector-count", "166")
    assert mkimage(tmp_path, payload, *common).returncode != 0
    warned = mkimage(tmp_path, payload, *common, "--check-vectors", "warn")
    assert warned.returncode == 0 and "--vector-count 166" in warned.stderr
    assert mkimage(tmp_path, payload, *common, "--check-vectors", "off").returncode == 0


def test_copy_ram_payload_counts_handlers_at_the_load_address(tmp_path: pathlib.Path) -> None:
    # Handlers point at the RAM copy, not the slot: the table is still found.
    payload = payload_with_vectors(0x24000000, 166)
    result = mkimage(tmp_path, payload, "--slot-base", "0x08020000", "--vector-table", "0x08020200",
                     "--load-addr", "0x24000000", "--copy-ram")
    assert result.returncode != 0
    assert "166 vectors" in result.stderr


def elf32(sections: list[tuple[str, int, int]], symbols: list[tuple[str, int, int]] = ()) -> bytes:
    """A minimal little-endian ELF32 with PROGBITS sections (name, addr, size) and symbols."""
    names = b"\0.shstrtab\0.symtab\0.strtab\0"
    offsets = {}
    for name, _, _ in sections:
        offsets[name] = len(names)
        names += name.encode() + b"\0"
    strtab = b"\0"
    symtab = bytes(16)
    for name, value, size in symbols:
        symtab += struct.pack("<IIIBBH", len(strtab), value, size, 0x11, 0, 1)
        strtab += name.encode() + b"\0"
    body = bytearray(bytes(52))
    blobs = []
    for _, _, size in sections:
        blobs.append(len(body))
        body += bytes(size)
    shstr_off = len(body); body += names
    sym_off = len(body); body += symtab
    str_off = len(body); body += strtab
    shoff = len(body)
    headers = [bytes(40)]
    for (name, addr, size), offset in zip(sections, blobs):
        headers.append(struct.pack("<IIIIIIIIII", offsets[name], 1, 6, addr, offset, size, 0, 0, 4, 0))
    shstrndx = len(headers)
    headers.append(struct.pack("<IIIIIIIIII", 1, 3, 0, 0, shstr_off, len(names), 0, 0, 1, 0))
    headers.append(struct.pack("<IIIIIIIIII", 11, 2, 0, 0, sym_off, len(symtab), shstrndx + 2, 1, 4, 16))
    headers.append(struct.pack("<IIIIIIIIII", 19, 3, 0, 0, str_off, len(strtab), 0, 0, 1, 0))
    body += b"".join(headers)
    ident = b"\x7fELF\x01\x01\x01" + bytes(9)
    struct.pack_into("<16sHHIIIIIHHHHHH", body, 0, ident, 2, 40, 1, 0, 0, shoff, 0,
                     52, 0, 0, 40, len(headers), shstrndx)
    return bytes(body)


def test_elf_gives_the_exact_vector_count(tmp_path: pathlib.Path) -> None:
    elf = tmp_path / "app.elf"
    # 2-entry payload (the estimate would see a tiny table), 149-entry table in the ELF.
    payload = payload_with_vectors(0x08008200, 2)
    elf.write_bytes(elf32([(".isr_vector", 0x08008200, 149 * 4), (".text", 0x08008454, 0x40)]))
    common = ("--slot-base", "0x08008000", "--vector-table", "0x08008200", "--elf", str(elf))
    failed = mkimage(tmp_path, payload, *common)
    assert failed.returncode != 0
    assert "section .isr_vector" in failed.stderr and "149 vectors" in failed.stderr
    elf.write_bytes(elf32([(".isr_vector", 0x08008400, 149 * 4)]))
    ok = mkimage(tmp_path, payload, "--slot-base", "0x08008000", "--vector-table", "0x08008400",
                 "--header-size", "0x400", "--elf", str(elf))
    assert ok.returncode == 0, ok.stderr
    # G4: 118 entries fit a 0x200 header.
    elf.write_bytes(elf32([(".isr_vector", 0x08004200, 118 * 4)]))
    g4 = mkimage(tmp_path, payload, "--slot-base", "0x08004000", "--vector-table", "0x08004200",
                 "--elf", str(elf))
    assert g4.returncode == 0, g4.stderr


def test_elf_symbol_is_used_without_a_vector_section(tmp_path: pathlib.Path) -> None:
    elf = tmp_path / "app.elf"
    elf.write_bytes(elf32([(".text", 0x08008200, 0x400)], [("g_pfnVectors", 0x08008200, 142 * 4)]))
    result = mkimage(tmp_path, payload_with_vectors(0x08008200, 2), "--slot-base", "0x08008000",
                     "--vector-table", "0x08008200", "--elf", str(elf))
    assert result.returncode != 0
    assert "symbol g_pfnVectors" in result.stderr and "142 vectors" in result.stderr


def test_elf_linked_for_another_slot_is_rejected(tmp_path: pathlib.Path) -> None:
    elf = tmp_path / "app.elf"
    elf.write_bytes(elf32([(".isr_vector", 0x90040400, 166 * 4)]))
    result = mkimage(tmp_path, payload_with_vectors(0x91040400, 166), "--slot-base", "0x91040000",
                     "--vector-table", "0x91040400", "--header-size", "0x400", "--elf", str(elf))
    assert result.returncode != 0
    assert "another slot" in result.stderr


def test_elf_without_a_vector_table_is_an_error(tmp_path: pathlib.Path) -> None:
    elf = tmp_path / "app.elf"
    elf.write_bytes(elf32([(".text", 0x08004200, 0x40)]))
    result = mkimage(tmp_path, payload_with_vectors(0x08004200, 2), "--slot-base", "0x08004000",
                     "--vector-table", "0x08004200", "--elf", str(elf))
    assert result.returncode != 0
    assert "no vector table found" in result.stderr
    off = mkimage(tmp_path, payload_with_vectors(0x08004200, 2), "--slot-base", "0x08004000",
                  "--vector-table", "0x08004200", "--elf", str(elf), "--check-vectors", "off")
    assert off.returncode == 0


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
