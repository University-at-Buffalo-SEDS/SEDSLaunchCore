"""tools/sign_bootloader.py, and a cross-check against the C verifier.

The cross-check builds tests/fixtures/hmac_verify_cli.c with the host C
compiler (or uses LAUNCHCORE_HMAC_VERIFY_CLI, which ctest sets). Run directly,
``python3 tests/host/test_sign_bootloader.py <cli>`` runs only the cross-check.
All keys are generated at run time.
"""

from __future__ import annotations

import hashlib
import hmac
import os
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import sign_bootloader  # noqa: E402

TOOL = ROOT / "tools" / "sign_bootloader.py"

# RFC 4231 section 4, HMAC-SHA-256 test cases 1-7: (key, data, mac prefix).
RFC4231 = [
    (b"\x0b" * 20, b"Hi There",
     "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"),
    (b"Jefe", b"what do ya want for nothing?",
     "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"),
    (b"\xaa" * 20, b"\xdd" * 50,
     "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"),
    (bytes(range(1, 26)), b"\xcd" * 50,
     "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b"),
    (b"\x0c" * 20, b"Test With Truncation", "a3b6167473100ee06e0c796c2955552b"),
    (b"\xaa" * 131, b"Test Using Larger Than Block-Size Key - Hash Key First",
     "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"),
    (b"\xaa" * 131,
     b"This is a test using a larger than block-size key and a larger than block-size data. "
     b"The key needs to be hashed before being used by the HMAC algorithm.",
     "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"),
]


def tool(*args: str) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, str(TOOL), *args], capture_output=True, text=True)


def keygen(path: Path) -> bytes:
    result = tool("keygen", "--output", str(path))
    assert result.returncode == 0, result.stderr
    return sign_bootloader.load_key(path)


def test_rfc4231_vectors() -> None:
    for key, data, mac in RFC4231:
        assert hmac.new(key, data, hashlib.sha256).hexdigest().startswith(mac)


def test_signature_is_hmac_of_image_sha256() -> None:
    key = bytes(range(32))  # TEST ONLY
    image = b"\x00\x20\x00\x20" + bytes(range(256)) * 3
    expected = hmac.new(key, hashlib.sha256(image).digest(), hashlib.sha256).digest()
    assert sign_bootloader.compute_signature(key, image) == expected
    assert len(expected) == sign_bootloader.SIGNATURE_BYTES


def test_keygen_writes_private_random_key(tmp_path: Path) -> None:
    first, second = tmp_path / "a.key", tmp_path / "sub" / "b.key"
    key_a, key_b = keygen(first), keygen(second)
    assert len(key_a) == 32 and key_a != key_b
    text = first.read_text()
    assert len(text.strip()) == 64 and text.endswith("\n")
    if os.name == "posix":
        assert stat.S_IMODE(first.stat().st_mode) == 0o600
        assert stat.S_IMODE(second.stat().st_mode) == 0o600


def test_keygen_never_overwrites_without_force(tmp_path: Path) -> None:
    path = tmp_path / "board.key"
    key = keygen(path)
    result = tool("keygen", "--output", str(path))
    assert result.returncode != 0 and "exists" in result.stderr
    assert sign_bootloader.load_key(path) == key
    result = tool("keygen", "--output", str(path), "--force")
    assert result.returncode == 0, result.stderr
    assert sign_bootloader.load_key(path) != key
    if os.name == "posix":
        assert stat.S_IMODE(path.stat().st_mode) == 0o600


def test_key_parsing_rejects_bad_keys() -> None:
    good = "ab" * 32
    assert sign_bootloader.parse_key(good) == bytes.fromhex(good)
    assert sign_bootloader.parse_key(" 0x" + good.upper() + "\n") == bytes.fromhex(good)
    for bad in ("ab" * 31, "ab" * 33, "zz" * 32, "", "00" * 32, "ff" * 32):
        try:
            sign_bootloader.parse_key(bad)
        except sign_bootloader.SignError:
            continue
        raise AssertionError(f"accepted bad key {bad!r}")


def test_load_key_warns_on_loose_permissions(tmp_path: Path, capsys) -> None:
    if os.name != "posix":
        return
    path = tmp_path / "loose.key"
    path.write_text("cd" * 32)
    path.chmod(0o644)
    sign_bootloader.load_key(path)
    assert "chmod 600" in capsys.readouterr().err


def test_sign_verify_and_mkbundle(tmp_path: Path) -> None:
    key_file = tmp_path / "board.key"
    key = keygen(key_file)
    boot = tmp_path / "boot.bin"
    boot.write_bytes(os.urandom(3000))
    sig = tmp_path / "boot.sig"
    result = tool("sign", "--key-file", str(key_file), "--bootloader", str(boot), "--output", str(sig))
    assert result.returncode == 0, result.stderr
    assert sig.read_bytes() == sign_bootloader.compute_signature(key, boot.read_bytes())
    assert tool("verify", "--key-file", str(key_file), "--bootloader", str(boot),
                "--signature", str(sig)).returncode == 0

    bundle = tmp_path / "boot.lcbundle"
    subprocess.check_call([sys.executable, str(ROOT / "tools" / "mkbundle.py"), "--bootloader", str(boot),
                           "--bootloader-version", "2", "--bootloader-signature", str(sig),
                           "--output", str(bundle)])
    header, payload, signature = sign_bootloader.parse_bundle(bundle.read_bytes())
    assert payload == boot.read_bytes() and signature == sig.read_bytes()
    assert header["bootloader_signature_size"] == 32
    assert tool("verify", "--key-file", str(key_file), "--bundle", str(bundle)).returncode == 0

    other = tmp_path / "other.key"
    keygen(other)
    result = tool("verify", "--key-file", str(other), "--bundle", str(bundle))
    assert result.returncode == 1 and "INVALID" in result.stderr


def test_sign_rejects_empty_and_oversized(tmp_path: Path) -> None:
    key_file = tmp_path / "board.key"
    keygen(key_file)
    empty = tmp_path / "empty.bin"
    empty.write_bytes(b"")
    assert tool("sign", "--key-file", str(key_file), "--bootloader", str(empty),
                "--output", str(tmp_path / "x.sig")).returncode != 0
    big = tmp_path / "big.bin"
    big.write_bytes(bytes(0x101))
    result = tool("sign", "--key-file", str(key_file), "--bootloader", str(big),
                  "--output", str(tmp_path / "y.sig"), "--max-size", "0x100")
    assert result.returncode != 0 and "holds" in result.stderr


def test_python_verify_matches_c_rules() -> None:
    key = os.urandom(32)
    image = os.urandom(500)
    sig = sign_bootloader.compute_signature(key, image)
    assert sign_bootloader.verify_signature(key, image, sig)
    assert not sign_bootloader.verify_signature(key, image, sig[:31])
    assert not sign_bootloader.verify_signature(key, image, sig + bytes(32))
    assert not sign_bootloader.verify_signature(key, image + b"\0", sig)


def run_crosscheck(cli: Path, workdir: Path) -> None:
    """Signatures from the tool verify in C; tampering is rejected in C."""
    def c_verify(key_path: Path, image_path: Path, sig_path: Path) -> int:
        return subprocess.run([str(cli), str(key_path), str(image_path), str(sig_path)]).returncode

    key_file = workdir / "cross.key"
    other_key = workdir / "other.key"
    for path in (key_file, other_key):
        if path.exists():
            path.unlink()
        assert tool("keygen", "--output", str(path)).returncode == 0
    for size in (1, 63, 64, 65, 1000, 70000):
        image = workdir / f"boot{size}.bin"
        image.write_bytes(os.urandom(size))
        sig = workdir / f"boot{size}.sig"
        result = tool("sign", "--key-file", str(key_file), "--bootloader", str(image), "--output", str(sig))
        assert result.returncode == 0, result.stderr
        assert c_verify(key_file, image, sig) == 0, f"C rejected a valid signature ({size} bytes)"

        data = bytearray(image.read_bytes())
        data[size // 2] ^= 0x01
        tampered_image = workdir / "tampered.bin"
        tampered_image.write_bytes(bytes(data))
        assert c_verify(key_file, tampered_image, sig) == 1

        signature = bytearray(sig.read_bytes())
        signature[size % 32] ^= 0x80
        tampered_sig = workdir / "tampered.sig"
        tampered_sig.write_bytes(bytes(signature))
        assert c_verify(key_file, image, tampered_sig) == 1

        short_sig = workdir / "short.sig"
        short_sig.write_bytes(sig.read_bytes()[:31])
        assert c_verify(key_file, image, short_sig) == 1
        long_sig = workdir / "long.sig"
        long_sig.write_bytes(sig.read_bytes() + bytes(32))
        assert c_verify(key_file, image, long_sig) == 1

        assert c_verify(other_key, image, sig) == 1


def build_cli(workdir: Path) -> Path | None:
    compiler = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not compiler:
        return None
    cli = workdir / "hmac_verify_cli"
    subprocess.check_call([
        compiler, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
        "-I", str(ROOT / "bootloader" / "include"),
        str(ROOT / "tests" / "fixtures" / "hmac_verify_cli.c"),
        str(ROOT / "bootloader" / "src" / "hmac_sha256.c"),
        str(ROOT / "bootloader" / "src" / "sha256.c"),
        "-o", str(cli),
    ])
    return cli


def test_c_cross_check(tmp_path: Path) -> None:
    env_cli = os.environ.get("LAUNCHCORE_HMAC_VERIFY_CLI")
    cli = Path(env_cli) if env_cli else build_cli(tmp_path)
    if cli is None:
        import pytest
        pytest.skip("no host C compiler")
    run_crosscheck(cli, tmp_path)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <hmac_verify_cli>", file=sys.stderr)
        raise SystemExit(2)
    with tempfile.TemporaryDirectory() as tmp:
        run_crosscheck(Path(sys.argv[1]).resolve(), Path(tmp))
    print("sign_bootloader C/Python cross-check ok")
