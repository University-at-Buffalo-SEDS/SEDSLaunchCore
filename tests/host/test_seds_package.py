"""tools/seds_package.py and the recovery tool's use of packages."""

import io
import struct
import subprocess
import sys
import zipfile
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import launchcore_recover as lcrp  # noqa: E402
import mkbootfactory  # noqa: E402
import seds_package as seds  # noqa: E402
from lcrp_crosscheck import make_image  # noqa: E402

A, B = 0x90040000, 0x91040000


@pytest.fixture
def bundle(tmp_path):
    boot = tmp_path / "boot.bin"
    boot.write_bytes(struct.pack("<2I", 0x24020000, 0x24000301) + bytes(range(200)) * 5)
    out = tmp_path / "boot.lcbundle"
    help_text = subprocess.run([sys.executable, ROOT / "tools/mkbundle.py", "--help"],
                               capture_output=True, text=True).stdout
    cmd = [sys.executable, ROOT / "tools/mkbundle.py", "--bootloader", boot, "--bootloader-version", "5",
           "--output", out]
    if "--no-sign" in help_text:
        cmd.append("--no-sign")
    done = subprocess.run(cmd, capture_output=True, text=True)
    assert done.returncode == 0, done.stderr
    return out.read_bytes()


def test_round_trip(bundle):
    images = {"A": make_image(A), "B": make_image(B)}
    data = seds.make("Board", images, bundle)
    assert data == seds.make("Board", images, bundle)
    manifest, members = seds.load(data, "Board")
    assert manifest["slot_base"] == {"A": "0x90040000", "B": "0x91040000"}
    assert manifest["bootloader_version"] == 5
    assert members["slotB.launchcore.img"] == images["B"]
    assert lcrp.image_bytes(data) == images["A"]  # recovery installs slot A
    assert lcrp.image_bytes(images["A"]) == images["A"]


def test_refusals(bundle):
    a = make_image(A)
    with pytest.raises(seds.PackageError, match="same slot"):
        seds.make("Board", {"A": a, "B": a})
    with pytest.raises(seds.PackageError, match="not a LaunchCore image"):
        seds.make("Board", {"A": bundle})
    data = seds.make("Board", {"A": a})
    with pytest.raises(seds.PackageError, match="for Board, not Other"):
        seds.load(data, "Other")
    changed = io.BytesIO()
    with zipfile.ZipFile(io.BytesIO(data)) as old, zipfile.ZipFile(changed, "w") as new:
        for name in old.namelist():
            content = old.read(name)
            new.writestr(name, content[:-1] + b"!" if name.endswith(".img") else content)
    with pytest.raises(seds.PackageError, match="SHA-256"):
        seds.load(changed.getvalue())
    with pytest.raises(lcrp.RecoveryError, match="SHA-256"):
        lcrp.image_bytes(changed.getvalue())
    with pytest.raises(lcrp.RecoveryError, match="damaged package"):
        lcrp.image_bytes(b"PK\x03\x04 cut short")


def test_bootloader_factory_file(bundle):
    copies, size = [0x080A0000, 0x080E0000], 0x20000
    text = mkbootfactory.intel_hex(mkbootfactory.build(b"\x01" * 672, 0x08000000, bundle, copies, size))
    memory, upper = {}, 0
    for line in text.split():
        raw = bytes.fromhex(line[1:])
        assert sum(raw) & 0xFF == 0
        if raw[3] == 4:
            upper = int.from_bytes(raw[4:6], "big") << 16
        elif raw[3] == 0:
            memory.update({upper + int.from_bytes(raw[1:3], "big") + i: v for i, v in enumerate(raw[4:-1])})
    read = lambda at, n: bytes(memory.get(at + i, 0xFF) for i in range(n))
    assert read(0x08000000, 673) == b"\x01" * 672 + b"\xFF"
    for base in copies:
        assert read(base, len(bundle)) == bundle
        assert read(base + size - 64, 64) == b"\xFF" * 32 + mkbootfactory.CONFIRMED
    assert all(at >= copies[0] or at < 0x08000000 + 704 for at in memory)  # nothing in between
    with pytest.raises(ValueError, match="CRC-32"):
        mkbootfactory.build(b"", 0, bundle[:-1] + b"!", copies, size)
    with pytest.raises(ValueError, match="a copy holds"):
        mkbootfactory.build(b"", 0, bundle, copies, 1024)
