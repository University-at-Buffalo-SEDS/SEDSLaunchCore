"""Encrypted key files (tools/launchcore_keyfile.py, tools/launchcore_keys.py).

Every key here is a throwaway generated in a pytest temp directory. KDF costs
are the documented minimum so the tests stay fast.
"""

from __future__ import annotations

import base64
import json
import os
import stat
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

pytest.importorskip("cryptography")

import launchcore_keyfile as kf  # noqa: E402

GOOD = "correct horse battery staple orbit"        # 5 words
OTHER = "lunar engine copper violet harbor marble"   # 6 words


def fast_kdf(kind: str = "argon2id") -> dict:
    if kind == "argon2id":
        return kf.new_kdf("argon2id", memory_mib=64, iterations=2)
    return kf.new_kdf("scrypt", memory_mib=128)


@pytest.fixture
def keyfile(tmp_path: Path) -> Path:
    path = tmp_path / "test.lckey"
    kf.create(path, GOOD, "test vehicle", ("e2e",), fast_kdf())
    return path


def test_round_trip_and_format(keyfile: Path) -> None:
    document = kf.load_document(keyfile)
    assert document["format"] == "launchcore-keyfile" and document["version"] == 1
    assert document["kdf"]["name"] == "argon2id"
    assert len(base64.b64decode(document["kdf"]["salt"])) == 32
    assert len(base64.b64decode(document["cipher"]["nonce"])) == 12
    assert "password_hash" not in json.dumps(document)
    if os.name == "posix":
        assert stat.S_IMODE(keyfile.stat().st_mode) == 0o600
    with kf.decrypt(document, GOOD) as keys:
        assert keys.public_key.hex() == document["public"]["signing"]["public_key"]
        assert f"0x{keys.key_id:08x}" == document["public"]["signing"]["key_id"]
        assert len(keys.secret("e2e")) == 32
        assert "seed" not in repr(keys) and keys.public_key.hex() not in repr(keys)
        signature = keys.sign(b"message")
    from cryptography.hazmat.primitives.asymmetric import ed25519
    ed25519.Ed25519PublicKey.from_public_bytes(bytes.fromhex(
        document["public"]["signing"]["public_key"])).verify(signature, b"message")


def test_plaintext_never_on_disk(keyfile: Path) -> None:
    with kf.decrypt(kf.load_document(keyfile), GOOD) as keys:
        secret_hex = keys.secret("e2e").hex()
        seed_hex = bytes(keys._seed).hex()
    text = keyfile.read_text()
    assert secret_hex not in text and seed_hex not in text


def test_wrong_passphrase_fails_cleanly(keyfile: Path) -> None:
    with pytest.raises(kf.KeyFileError, match="wrong passphrase, or the key file was modified"):
        kf.decrypt(kf.load_document(keyfile), OTHER)


@pytest.mark.parametrize("mutate", [
    lambda d: d.__setitem__("label", "evil"),
    lambda d: d["public"]["signing"].__setitem__("public_key", "00" * 32),
    lambda d: d["public"].__setitem__("secrets", []),
    lambda d: d["kdf"].__setitem__("iterations", d["kdf"]["iterations"] + 1),
    lambda d: d["cipher"].__setitem__("nonce", base64.b64encode(bytes(12)).decode()),
    lambda d: d.__setitem__("ciphertext", base64.b64encode(
        bytes([base64.b64decode(d["ciphertext"])[0] ^ 1]) + base64.b64decode(d["ciphertext"])[1:]).decode()),
])
def test_tampering_is_detected(keyfile: Path, mutate) -> None:
    document = kf.load_document(keyfile)
    mutate(document)
    with pytest.raises(kf.KeyFileError):
        kf.decrypt(document, GOOD)


def test_rekey(keyfile: Path) -> None:
    before = kf.load_document(keyfile)
    with kf.decrypt(before, GOOD) as keys:
        public, secret = keys.public_key, keys.secret("e2e")
    kf.rekey(keyfile, GOOD, OTHER)
    after = kf.load_document(keyfile)
    assert after["kdf"]["salt"] != before["kdf"]["salt"]
    assert after["cipher"]["nonce"] != before["cipher"]["nonce"]
    with pytest.raises(kf.KeyFileError):
        kf.decrypt(after, GOOD)
    with kf.decrypt(after, OTHER) as keys:
        assert keys.public_key == public and keys.secret("e2e") == secret
    with pytest.raises(kf.KeyFileError, match="wrong passphrase"):
        kf.rekey(keyfile, GOOD, GOOD)


def test_add_secret_and_params(keyfile: Path) -> None:
    kf.rekey(keyfile, GOOD, GOOD, add_secrets={"radio": b"\x11" * 32}, check_passphrase=False)
    with kf.decrypt(kf.load_document(keyfile), GOOD) as keys:
        assert keys.secret_names() == ["e2e", "radio"]
    with pytest.raises(kf.KeyFileError, match="already exists"):
        kf.rekey(keyfile, GOOD, GOOD, add_secrets={"radio": b"\x22" * 32}, check_passphrase=False)


def test_scrypt_fallback(tmp_path: Path) -> None:
    path = tmp_path / "s.lckey"
    kf.create(path, GOOD, "", (), fast_kdf("scrypt"))
    document = kf.load_document(path)
    assert document["kdf"]["name"] == "scrypt" and document["kdf"]["log2_n"] >= 17
    with kf.decrypt(document, GOOD) as keys:
        assert len(keys.public_key) == 32


def test_argon2_without_argon2_cffi(keyfile: Path, monkeypatch) -> None:
    """cryptography's Argon2id derives the same key as argon2-cffi."""
    pytest.importorskip("argon2")
    pytest.importorskip("cryptography.hazmat.primitives.kdf.argon2")
    document = kf.load_document(keyfile)
    expected = kf.derive_key(GOOD, document["kdf"])
    monkeypatch.setitem(sys.modules, "argon2.low_level", None)
    monkeypatch.setitem(sys.modules, "argon2", None)
    assert kf.derive_key(GOOD, document["kdf"]) == expected


def test_kdf_minimums(tmp_path: Path) -> None:
    with pytest.raises(kf.KeyFileError, match="below the minimum"):
        kf.new_kdf("argon2id", memory_mib=32)
    with pytest.raises(kf.KeyFileError, match="below the minimum"):
        kf.new_kdf("argon2id", iterations=1)
    weak = {"name": "scrypt", "log2_n": 14, "r": 8, "p": 1, "salt": base64.b64encode(bytes(32)).decode()}
    with pytest.raises(kf.KeyFileError):
        kf.check_kdf_params(weak)
    default = kf.new_kdf("argon2id")
    assert default["memory_kib"] == 256 * 1024 and default["iterations"] >= 3


def test_never_overwrites(keyfile: Path) -> None:
    with pytest.raises(kf.KeyFileError, match="already exists"):
        kf.create(keyfile, GOOD, "", (), fast_kdf())


@pytest.mark.parametrize("passphrase, ok", [
    ("correct horse battery staple orbit", True),
    ("Correct-Horse-Battery-Staple-Orbit-Lunar", True),
    ("correct horse battery staple", False),          # 4 words
    ("horse horse horse horse horse", False),          # repeated
    ("short", False),
    ("aaaaaaaaaaaaaaaaaaaaaaaaaaaa", False),          # long but predictable
    ("12345678901234567890", False),
    ("k3#Vq9!xLm2@Rt8$Wp5&Zy", True),                  # 22 random chars
    (" correct horse battery staple orbit", False),    # whitespace
    ("correct horse in a battery staple orbit", True),  # short words allowed, 5 long ones
    ("correct horse in a battery of staple", False),   # only 4 words of 3+ letters
    ("in a of to at by", False),                       # no long words
])
def test_passphrase_policy(passphrase: str, ok: bool) -> None:
    assert (kf.passphrase_problem(passphrase) is None) is ok


def test_weak_passphrase_refused(tmp_path: Path) -> None:
    with pytest.raises(kf.KeyFileError, match="passphrase rejected"):
        kf.create(tmp_path / "w.lckey", "hunter2", "", (), fast_kdf())
    assert not (tmp_path / "w.lckey").exists()


def test_passphrase_sources(tmp_path: Path) -> None:
    secret_file = tmp_path / "pass"
    secret_file.write_text(GOOD + "\n")
    secret_file.chmod(0o600)
    assert kf.PassphraseSource(file=secret_file, env={}).read() == GOOD
    assert kf.PassphraseSource(env={kf.ENV_PASSPHRASE_FILE: str(secret_file)}).read() == GOOD
    assert kf.PassphraseSource(env={kf.ENV_PASSPHRASE: GOOD}).read() == GOOD
    read_fd, write_fd = os.pipe()
    os.write(write_fd, (GOOD + "\n").encode())
    os.close(write_fd)
    assert kf.PassphraseSource(fd=read_fd, env={}).read() == GOOD
    os.close(read_fd)
    asked = []
    tty = kf.PassphraseSource(env={}, prompt=lambda text: asked.append(text) or GOOD, isatty=lambda: True)
    assert tty.read() == GOOD and asked
    with pytest.raises(kf.KeyFileError, match="no terminal"):
        kf.PassphraseSource(env={}, isatty=lambda: False).read()
    if os.name == "posix":
        secret_file.chmod(0o644)
        with pytest.raises(kf.KeyFileError, match="chmod 600"):
            kf.PassphraseSource(file=secret_file, env={}).read()


def test_new_passphrase_prompted_twice() -> None:
    answers = iter([GOOD, "different words entirely here now"])
    source = kf.PassphraseSource(env={}, prompt=lambda text: next(answers), isatty=lambda: True)
    with pytest.raises(kf.KeyFileError, match="do not match"):
        kf.read_new_passphrase(source)


def test_public_key_text_round_trip(keyfile: Path) -> None:
    document = kf.load_document(keyfile)
    text = kf.public_key_text(document)
    assert kf.parse_public_key_text(text).hex() == document["public"]["signing"]["public_key"]
    with pytest.raises(kf.KeyFileError):
        kf.parse_public_key_text(text + "ed25519:" + "11" * 32 + "\n")


def run_keys(*args: str, passfile: Path) -> subprocess.CompletedProcess:
    env = dict(os.environ, LAUNCHCORE_NO_VENV="1")
    env.pop(kf.ENV_PASSPHRASE, None)
    return subprocess.run([sys.executable, str(ROOT / "tools" / "launchcore_keys.py"), *args,
                           "--passphrase-file", str(passfile)], capture_output=True, text=True, env=env)


def test_cli_never_prints_key_material(tmp_path: Path) -> None:
    passfile = tmp_path / "pass"
    passfile.write_text(GOOD + "\n")
    passfile.chmod(0o600)
    key = tmp_path / "cli.lckey"
    out = run_keys("new", "--key-file", str(key), "--secret", "e2e", "--kdf-memory-mib", "64",
                   "--kdf-iterations", "2", passfile=passfile)
    assert out.returncode == 0, out.stderr
    pub = tmp_path / "cli.pub"
    assert run_keys("public", "--key-file", str(key), "--output", str(pub), passfile=passfile).returncode == 0
    info = run_keys("info", "--key-file", str(key), "--verify", passfile=passfile)
    check = run_keys("check-pub", "--key-file", str(key), "--pub", str(pub), passfile=passfile)
    assert info.returncode == 0 and check.returncode == 0
    with kf.decrypt(kf.load_document(key), GOOD) as keys:
        secret_hex, seed_hex = keys.secret("e2e").hex(), bytes(keys._seed).hex()
    for result in (out, info, check):
        assert secret_hex not in result.stdout + result.stderr
        assert seed_hex not in result.stdout + result.stderr
    assert "ed25519:" in pub.read_text()
    wrong = tmp_path / "wrong"
    wrong.write_text(OTHER + "\n")
    wrong.chmod(0o600)
    failed = run_keys("public", "--key-file", str(key), "--output", str(tmp_path / "x.pub"), passfile=wrong)
    assert failed.returncode == 1 and "wrong passphrase" in failed.stderr
    assert not (tmp_path / "x.pub").exists()
