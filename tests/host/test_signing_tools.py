"""mkimage.py / mkbundle.py / launchcore_sign.py signing, checked in Python and
against the bootloader's C verifier. Throwaway keys in temp directories only."""

from __future__ import annotations

import os
import struct
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))

pytest.importorskip("cryptography")

import launchcore_keyfile as kf  # noqa: E402
import launchcore_signing as signing  # noqa: E402
import signing_crosscheck as cross  # noqa: E402

PASS = "orbit lantern quartz meadow falcon"


@pytest.fixture(scope="module")
def keys_dir(tmp_path_factory) -> Path:
    d = tmp_path_factory.mktemp("keys")
    (d / "pass").write_text(PASS + "\n")
    (d / "pass").chmod(0o600)
    kf.create(d / "a.lckey", PASS, "test A", ("e2e",), kf.new_kdf("argon2id", 64, 2))
    kf.create(d / "b.lckey", PASS, "test B", (), kf.new_kdf("argon2id", 64, 2))
    for name in ("a", "b"):
        (d / f"{name}.pub").write_text(kf.public_key_text(kf.load_document(d / f"{name}.lckey")))
    return d


def tool(*args: str, check: bool = True) -> subprocess.CompletedProcess:
    env = dict(os.environ, LAUNCHCORE_NO_VENV="1")
    result = subprocess.run([sys.executable, *args], capture_output=True, text=True, env=env, cwd=ROOT)
    if check:
        assert result.returncode == 0, result.stderr
    return result


def payload(tmp_path: Path) -> Path:
    data = bytearray(512)
    struct.pack_into("<II", data, 0, 0x20010000, 0x08010201)
    path = tmp_path / "app.bin"
    path.write_bytes(bytes(data))
    return path


def mkimage(tmp_path: Path, out: str, *extra: str, check: bool = True) -> subprocess.CompletedProcess:
    return tool("tools/mkimage.py", "--input", str(payload(tmp_path)), "--output", str(tmp_path / out),
                "--slot-base", "0x08010000", "--vector-table", "0x08010200", "--version", "1.2.3",
                "--check-vectors", "off", *extra, check=check)


def test_mkimage_default_unsigned_and_no_sign_label(tmp_path: Path) -> None:
    mkimage(tmp_path, "plain.img")
    plain = signing.parse_image((tmp_path / "plain.img").read_bytes())
    assert not plain.signed and not plain.nosign
    result = mkimage(tmp_path, "bench.img", "--no-sign")
    assert "NO-SIGN" in result.stderr
    bench = signing.parse_image((tmp_path / "bench.img").read_bytes())
    assert bench.nosign and not bench.signed
    info = tool("tools/inspect_image.py", str(tmp_path / "bench.img")).stdout
    assert "UNSIGNED (--no-sign)" in info


def test_mkimage_sign_key(tmp_path: Path, keys_dir: Path) -> None:
    result = mkimage(tmp_path, "signed.img", "--sign-key", str(keys_dir / "a.lckey"),
                     "--passphrase-file", str(keys_dir / "pass"))
    assert "signed" in result.stdout
    data = (tmp_path / "signed.img").read_bytes()
    pub_a = kf.parse_public_key_text((keys_dir / "a.pub").read_text())
    pub_b = kf.parse_public_key_text((keys_dir / "b.pub").read_text())
    assert signing.verify_image(data, [pub_a]) and not signing.verify_image(data, [pub_b])
    verify = tool("tools/launchcore_sign.py", "verify", "--pub", str(keys_dir / "a.pub"), str(tmp_path / "signed.img"))
    assert "valid" in verify.stdout
    refused = tool("tools/launchcore_sign.py", "verify", "--pub", str(keys_dir / "b.pub"),
                   str(tmp_path / "signed.img"), check=False)
    assert refused.returncode == 1 and "INVALID" in refused.stdout


def test_mkimage_sign_key_wrong_passphrase(tmp_path: Path, keys_dir: Path) -> None:
    wrong = tmp_path / "wrong"
    wrong.write_text("these are not the right words\n")
    wrong.chmod(0o600)
    result = mkimage(tmp_path, "x.img", "--sign-key", str(keys_dir / "a.lckey"), "--passphrase-file", str(wrong),
                     check=False)
    assert result.returncode != 0 and "wrong passphrase" in result.stderr
    assert not (tmp_path / "x.img").exists()


def test_sign_cli_in_place_multiple_and_resign(tmp_path: Path, keys_dir: Path) -> None:
    mkimage(tmp_path, "a.img")
    (tmp_path / "b.img").write_bytes((tmp_path / "a.img").read_bytes())
    tool("tools/launchcore_sign.py", "image", "--key-file", str(keys_dir / "a.lckey"),
         "--passphrase-file", str(keys_dir / "pass"), str(tmp_path / "a.img"), str(tmp_path / "b.img"))
    for name in ("a.img", "b.img"):
        assert signing.parse_image((tmp_path / name).read_bytes()).signed
    again = tool("tools/launchcore_sign.py", "image", "--key-file", str(keys_dir / "b.lckey"),
                 "--passphrase-file", str(keys_dir / "pass"), str(tmp_path / "a.img"), check=False)
    assert again.returncode == 1 and "already signed" in again.stderr
    tool("tools/launchcore_sign.py", "image", "--key-file", str(keys_dir / "b.lckey"),
         "--passphrase-file", str(keys_dir / "pass"), "--resign", str(tmp_path / "a.img"))
    pub_b = kf.parse_public_key_text((keys_dir / "b.pub").read_text())
    assert signing.verify_image((tmp_path / "a.img").read_bytes(), [pub_b])


def test_signing_refuses_corrupt_image(tmp_path: Path, keys_dir: Path) -> None:
    mkimage(tmp_path, "c.img")
    data = bytearray((tmp_path / "c.img").read_bytes())
    data[-1] ^= 1
    (tmp_path / "c.img").write_bytes(bytes(data))
    result = tool("tools/launchcore_sign.py", "image", "--key-file", str(keys_dir / "a.lckey"),
                  "--passphrase-file", str(keys_dir / "pass"), str(tmp_path / "c.img"), check=False)
    assert result.returncode == 1 and "CRC32" in result.stderr


def test_mkbundle_signing_modes(tmp_path: Path, keys_dir: Path) -> None:
    bootloader = tmp_path / "bl.bin"
    bootloader.write_bytes(b"\xA5" * 3000)
    common = ["tools/mkbundle.py", "--bootloader", str(bootloader), "--bootloader-version", "4"]
    missing = tool(*common, "--output", str(tmp_path / "x.lcbundle"), check=False)
    assert missing.returncode != 0 and "--sign-key" in missing.stderr
    tool(*common, "--output", str(tmp_path / "s.lcbundle"), "--sign-key", str(keys_dir / "a.lckey"),
         "--passphrase-file", str(keys_dir / "pass"))
    pub_a = kf.parse_public_key_text((keys_dir / "a.pub").read_text())
    assert signing.verify_bundle((tmp_path / "s.lcbundle").read_bytes(), [pub_a])
    nosign = tool(*common, "--output", str(tmp_path / "n.lcbundle"), "--no-sign")
    assert "NO-SIGN" in nosign.stderr
    header, _ = signing.parse_bundle((tmp_path / "n.lcbundle").read_bytes())
    assert header["bootloader_signature_size"] == 0
    tool("tools/launchcore_sign.py", "bundle", "--key-file", str(keys_dir / "b.lckey"),
         "--passphrase-file", str(keys_dir / "pass"), str(tmp_path / "n.lcbundle"))
    pub_b = kf.parse_public_key_text((keys_dir / "b.pub").read_text())
    assert signing.verify_bundle((tmp_path / "n.lcbundle").read_bytes(), [pub_b])
    # An unsigned application cannot ride in a signed bundle.
    mkimage(tmp_path, "app.img")
    mixed = tool(*common, "--app", str(tmp_path / "app.img"), "--output", str(tmp_path / "m.lcbundle"),
                 "--sign-key", str(keys_dir / "a.lckey"), "--passphrase-file", str(keys_dir / "pass"), check=False)
    assert mixed.returncode != 0 and "unsigned --app" in mixed.stderr


def test_provision_blob_format(keys_dir: Path) -> None:
    with kf.open_keys(keys_dir / "a.lckey", kf.PassphraseSource(file=keys_dir / "pass", env={})) as keys:
        blob = signing.build_provision([(signing.TAGS["device-name"], b"h7-001"),
                                        (signing.TAGS["e2e-key"], keys.secret("e2e"))], 3, bytes(range(12)), keys)
        e2e = keys.secret("e2e")
        public = keys.public_key
    parsed = signing.parse_provision(blob)
    assert parsed["sequence"] == 3 and parsed["flags"] == signing.PROVISION_FLAG_SIGNED
    assert parsed["device_uid"] == bytes(range(12)) + bytes(4)
    assert parsed["entries"] == [(1, b"h7-001"), (2, e2e)]
    assert len(blob) % 4 == 0 and len(blob) <= signing.PROVISION_MAX_SIZE
    assert signing.verify(public, blob[-64:], signing.DOMAIN_PROVISION + blob[:-64])
    unsigned = signing.build_provision([(0x8001, b"x")], 1)
    assert signing.parse_provision(unsigned)["signature"] == bytes(64)
    with pytest.raises(signing.SigningError):
        signing.build_provision([(1, b"a"), (1, b"b")], 1)
    with pytest.raises(signing.SigningError):
        signing.build_provision([(0x8000, bytes(2000))], 1)
    with pytest.raises(signing.SigningError):
        signing.build_provision([(1, b"a")], 0)


def test_python_signatures_verified_by_c(tmp_path: Path) -> None:
    cli = cross.build_cli(tmp_path)
    if cli is None:
        pytest.skip("no host C compiler")
    cross.crosscheck(cli)
