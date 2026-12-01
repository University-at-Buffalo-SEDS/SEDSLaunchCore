"""OS password store support (tools/launchcore_keystore.py, launchcore_keys.py
remember/forget/info, and the store step in every tool that reads a passphrase).

Only fake keyring backends are used (tests/host/fake_keyring_backend.py);
conftest.py points every other lookup at keyring's fail backend, so the real
store of the machine running the tests is never touched. Keys are throwaways.
"""

from __future__ import annotations

import json
import os
import struct
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(HERE))

pytest.importorskip("cryptography")
pytest.importorskip("keyring")

import launchcore_keyfile as kf  # noqa: E402
import launchcore_keystore as ks  # noqa: E402
import launchcore_signing as signing  # noqa: E402
from fake_keyring_backend import MemoryFake  # noqa: E402

GOOD = "correct horse battery staple orbit"
OTHER = "lunar engine copper violet harbor marble"
THIRD = "amber rocket willow thunder pepper canyon"


def fast_kdf() -> dict:
    return kf.new_kdf("argon2id", memory_mib=64, iterations=2)


@pytest.fixture
def keyfile(tmp_path: Path) -> Path:
    path = tmp_path / "test.lckey"
    kf.create(path, GOOD, "test vehicle", ("e2e",), fast_kdf())
    return path


def prompting(*answers: str, tty: bool = True):
    """A PassphraseSource with no explicit source and scripted answers."""
    asked = []
    queue = list(answers)

    def prompt(text: str) -> str:
        asked.append(text)
        if not queue:
            raise AssertionError(f"unexpected prompt {text!r}")
        return queue.pop(0)

    return kf.PassphraseSource(env={}, prompt=prompt, isatty=lambda: tty), asked


class Logs(list):
    def __call__(self, message: str) -> None:
        self.append(message)


def store_with(fake=None, log=None) -> ks.PasswordStore:
    return ks.PasswordStore(fake if fake is not None else MemoryFake(), log=log or Logs())


# ---------------------------------------------------------------------------
# Store and account naming
# ---------------------------------------------------------------------------

def test_account_named_by_key_id_and_fingerprint(keyfile: Path, tmp_path: Path) -> None:
    document = kf.load_document(keyfile)
    signing_info = document["public"]["signing"]
    name = ks.account(document)
    assert name == f"{signing_info['key_id']} {signing_info['fingerprint']}"
    assert ks.SERVICE == "SEDSLaunchCore"
    # Renaming or moving the file keeps the account; another key file differs.
    moved = tmp_path / "elsewhere" / "renamed.lckey"
    moved.parent.mkdir()
    keyfile.rename(moved)
    assert ks.account(kf.load_document(moved)) == name
    kf.create(tmp_path / "other.lckey", GOOD, "", (), fast_kdf())
    assert ks.account(kf.load_document(tmp_path / "other.lckey")) != name


def test_store_get_set_delete() -> None:
    fake = MemoryFake()
    store = store_with(fake)
    assert store.available and store.contains("0x1 SHA256:aa") is False
    store.set("0x1 SHA256:aa", GOOD)
    assert fake.entries == {("SEDSLaunchCore", "0x1 SHA256:aa"): GOOD}
    assert store.get("0x1 SHA256:aa") == GOOD and store.contains("0x1 SHA256:aa") is True
    assert store.delete("0x1 SHA256:aa") is True
    assert store.delete("0x1 SHA256:aa") is False
    assert fake.entries == {}


@pytest.mark.parametrize("backend_path", ["keyring.backends.fail.Keyring", "keyring.backends.null.Keyring"])
def test_no_backend_is_unavailable(backend_path: str) -> None:
    module, name = backend_path.rsplit(".", 1)
    backend = getattr(__import__(module, fromlist=[name]), name)()
    store = store_with(backend)
    assert not store.available and "no OS password store" in store.reason
    assert store.get("x") is None and store.contains("x") is None
    with pytest.raises(ks.StoreError, match="cannot use the OS password store"):
        store.set("x", GOOD)
    with pytest.raises(ks.StoreError):
        store.delete("x")


def _fake_in_module(module: str):
    cls = type("PlaintextKeyring", (MemoryFake,), {"__module__": module})
    return cls()


@pytest.mark.parametrize("module", ["keyrings.alt.file", "keyrings.alt.Windows", "keyrings.alt.pyfs"])
def test_insecure_backends_refused(module: str) -> None:
    backend = _fake_in_module(module)
    store = store_with(backend)
    assert not store.available and "refusing" in store.reason and "not an OS password store" in store.reason
    with pytest.raises(ks.StoreError):
        store.set("x", GOOD)
    assert backend.entries == {}


def test_chainer_takes_first_acceptable_member(monkeypatch) -> None:
    from keyring.backends import chainer
    good = MemoryFake()
    plaintext = _fake_in_module("keyrings.alt.file")
    monkeypatch.setattr(chainer.ChainerBackend, "backends", [plaintext, good])
    assert ks.select_backend(chainer.ChainerBackend()) is good
    monkeypatch.setattr(chainer.ChainerBackend, "backends", [plaintext])
    with pytest.raises(ks.StoreUnavailable, match="refusing"):
        ks.select_backend(chainer.ChainerBackend())
    monkeypatch.setattr(chainer.ChainerBackend, "backends", [])
    with pytest.raises(ks.StoreUnavailable, match="no OS password store"):
        ks.select_backend(chainer.ChainerBackend())


def test_missing_package_and_broken_backends_never_crash(monkeypatch) -> None:
    def missing():
        raise ks.StoreUnavailable("the 'keyring' package is not installed")
    store = ks.PasswordStore(loader=missing, log=Logs())
    assert not store.available and "not installed" in store.reason and store.get("x") is None

    class Locked(Exception):
        pass
    Locked.__name__ = "KeyringLocked"

    class LockedBackend(MemoryFake):
        def get_password(self, service, username):
            raise Locked("Failed to unlock the collection")
    store = store_with(LockedBackend())
    assert store.get("x") is None and not store.available and "locked" in store.reason

    class NoBus(MemoryFake):
        def set_password(self, service, username, password):
            raise RuntimeError(f"dbus said no to {password}")
    store = store_with(NoBus())
    with pytest.raises(ks.StoreError) as error:
        store.set("x", GOOD)
    assert GOOD not in str(error.value)  # backend messages are not echoed


def test_default_loader_honours_keyring_choice(monkeypatch) -> None:
    import keyring
    fake = MemoryFake()
    monkeypatch.setattr(keyring, "get_keyring", lambda: fake)
    store = ks.PasswordStore(log=Logs())
    assert store.available
    store.set("a", GOOD)
    assert fake.entries[("SEDSLaunchCore", "a")] == GOOD


def test_disabled_flag_and_environment() -> None:
    assert ks.disabled(True, {}) and not ks.disabled(False, {})
    assert ks.disabled(False, {ks.ENV_NO_KEYRING: "1"}) and not ks.disabled(False, {ks.ENV_NO_KEYRING: "0"})
    assert ks.store_for(True) is None
    assert ks.store_for(False, {ks.ENV_NO_KEYRING: "yes"}) is None


def test_friendly_names() -> None:
    from keyring.backends import SecretService
    assert "Secret Service" in ks.describe(SecretService.Keyring())
    assert ks.describe(MemoryFake()) == MemoryFake().name


# ---------------------------------------------------------------------------
# Lookup order
# ---------------------------------------------------------------------------

def test_explicit_source_beats_store(keyfile: Path, tmp_path: Path) -> None:
    fake = MemoryFake()
    name = ks.account(kf.load_document(keyfile))
    fake.entries[("SEDSLaunchCore", name)] = OTHER  # wrong on purpose: must not be read
    passfile = tmp_path / "pass"
    passfile.write_text(GOOD + "\n")
    passfile.chmod(0o600)
    unlocked = ks.unlock(keyfile, kf.PassphraseSource(file=passfile, env={}), store_with(fake))
    unlocked.keys.wipe()
    assert unlocked.origin == "explicit" and fake.reads == 0
    unlocked = ks.unlock(keyfile, kf.PassphraseSource(env={kf.ENV_PASSPHRASE: GOOD}), store_with(fake))
    unlocked.keys.wipe()
    assert unlocked.origin == "explicit" and fake.reads == 0


def test_store_beats_prompt(keyfile: Path) -> None:
    fake = MemoryFake()
    fake.entries[("SEDSLaunchCore", ks.account(kf.load_document(keyfile)))] = GOOD
    source, asked = prompting()
    log = Logs()
    with ks.open_keys(keyfile, source, store_with(fake), log=log) as keys:
        assert len(keys.secret("e2e")) == 32
    assert asked == [] and any("using the passphrase" in line for line in log)
    assert not any(GOOD in line for line in log)


def test_store_works_without_a_terminal(keyfile: Path) -> None:
    fake = MemoryFake()
    fake.entries[("SEDSLaunchCore", ks.account(kf.load_document(keyfile)))] = GOOD
    source, _ = prompting(tty=False)
    assert ks.unlock(keyfile, source, store_with(fake)).origin == "store"


def test_no_entry_prompts_then_offers_to_save(keyfile: Path, tmp_path: Path) -> None:
    fake = MemoryFake()
    name = ks.account(kf.load_document(keyfile))
    prefs = ks.Preferences(tmp_path / "prefs.json")
    questions = []

    def answer(text):
        return lambda q: questions.append(q) or text

    # "N" (the default): nothing stored, asked again next time.
    for reply in ("", "n"):
        source, asked = prompting(GOOD)
        unlocked = ks.unlock(keyfile, source, store_with(fake), log=Logs(), confirm=answer(reply), preferences=prefs)
        unlocked.keys.wipe()
        assert unlocked.origin == "prompt" and len(asked) == 1
    assert len(questions) == 2 and fake.entries == {}
    assert "Save this passphrase in" in questions[0] and "[y/N/never]" in questions[0]
    # "y": stored under the key's account; the next run needs no prompt.
    source, _ = prompting(GOOD)
    ks.unlock(keyfile, source, store_with(fake), log=Logs(), confirm=answer("y"), preferences=prefs).keys.wipe()
    assert fake.entries == {("SEDSLaunchCore", name): GOOD}
    source, asked = prompting()
    assert ks.unlock(keyfile, source, store_with(fake), log=Logs(), confirm=answer("y")).origin == "store"
    assert asked == [] and len(questions) == 3
    assert not any(GOOD in q for q in questions)


def test_never_is_remembered_per_key(keyfile: Path, tmp_path: Path) -> None:
    fake = MemoryFake()
    prefs = ks.Preferences(tmp_path / "cfg" / "keyring.json")
    questions = []
    source, _ = prompting(GOOD)
    ks.unlock(keyfile, source, store_with(fake), log=Logs(), preferences=prefs,
              confirm=lambda q: questions.append(q) or "never").keys.wipe()
    assert len(questions) == 1 and fake.entries == {}
    saved = json.loads((tmp_path / "cfg" / "keyring.json").read_text())
    assert saved == {"never_offer": [ks.account(kf.load_document(keyfile))]}
    assert GOOD not in (tmp_path / "cfg" / "keyring.json").read_text()
    source, asked = prompting(GOOD)
    ks.unlock(keyfile, source, store_with(fake), log=Logs(), preferences=prefs,
              confirm=lambda q: questions.append(q) or "y").keys.wipe()
    assert len(asked) == 1 and len(questions) == 1  # not asked again
    # Another key is still offered.
    other = tmp_path / "other.lckey"
    kf.create(other, GOOD, "", (), fast_kdf())
    source, _ = prompting(GOOD)
    ks.unlock(other, source, store_with(fake), log=Logs(), preferences=prefs,
              confirm=lambda q: questions.append(q) or "n").keys.wipe()
    assert len(questions) == 2
    prefs.set_never(ks.account(kf.load_document(keyfile)), False)
    assert not prefs.never(ks.account(kf.load_document(keyfile)))


def test_no_offer_without_tty_store_or_when_disabled(keyfile: Path, tmp_path: Path) -> None:
    from keyring.backends import fail

    def never_called(q):
        raise AssertionError("must not ask")
    prefs = ks.Preferences(tmp_path / "prefs.json")
    source, _ = prompting(GOOD)
    ks.unlock(keyfile, source, None, log=Logs(), confirm=never_called, preferences=prefs).keys.wipe()
    source, _ = prompting(GOOD)
    ks.unlock(keyfile, source, store_with(fail.Keyring()), log=Logs(), confirm=never_called,
              preferences=prefs).keys.wipe()
    source, _ = prompting(GOOD)
    ks.unlock(keyfile, source, store_with(_fake_in_module("keyrings.alt.file")), log=Logs(),
              confirm=never_called, preferences=prefs).keys.wipe()
    source, _ = prompting(GOOD)
    ks.unlock(keyfile, source, store_with(), log=Logs(), confirm=never_called, preferences=prefs,
              offer=False).keys.wipe()
    # Explicit passphrase sources are never offered either.
    ks.unlock(keyfile, kf.PassphraseSource(env={kf.ENV_PASSPHRASE: GOOD}, isatty=lambda: True), store_with(),
              log=Logs(), confirm=never_called, preferences=prefs).keys.wipe()


def test_no_tty_no_offer(keyfile: Path, tmp_path: Path) -> None:
    class NoTty(kf.PassphraseSource):
        pass
    calls = iter([True, False])  # the prompt sees a terminal; the offer check does not
    source = NoTty(env={}, prompt=lambda q: GOOD, isatty=lambda: next(calls))
    ks.unlock(keyfile, source, store_with(), log=Logs(), preferences=ks.Preferences(tmp_path / "p.json"),
              confirm=lambda q: (_ for _ in ()).throw(AssertionError("asked"))).keys.wipe()


def test_config_dir_per_platform(monkeypatch, tmp_path: Path) -> None:
    assert ks.config_dir({ks.ENV_CONFIG_DIR: str(tmp_path)}) == tmp_path
    if os.name != "nt" and sys.platform != "darwin":
        assert ks.config_dir({"XDG_CONFIG_HOME": str(tmp_path)}) == tmp_path / "launchcore"


def test_disabled_store_prompts(keyfile: Path) -> None:
    source, asked = prompting(GOOD)
    assert ks.unlock(keyfile, source, None).origin == "prompt" and len(asked) == 1


@pytest.mark.parametrize("backend", ["fail", "plaintext"])
def test_unusable_store_notes_once_and_prompts(keyfile: Path, backend: str) -> None:
    from keyring.backends import fail
    raw = fail.Keyring() if backend == "fail" else _fake_in_module("keyrings.alt.file")
    log = Logs()
    store = ks.PasswordStore(raw, log=log)
    for _ in range(2):
        source, asked = prompting(GOOD)
        ks.unlock(keyfile, source, store, log=log).keys.wipe()
        assert len(asked) == 1
    assert len(log) == 1 and log[0].startswith("OS password store not used")
    if backend == "plaintext":
        assert raw.entries == {}


def test_wrong_stored_passphrase_prompts_and_offers_update(keyfile: Path) -> None:
    fake = MemoryFake()
    name = ks.account(kf.load_document(keyfile))
    fake.entries[("SEDSLaunchCore", name)] = OTHER  # e.g. rekeyed on another machine
    log = Logs()
    source, asked = prompting(GOOD)
    questions = []
    unlocked = ks.unlock(keyfile, source, store_with(fake, log), log=log,
                         confirm=lambda q: questions.append(q) or "y")
    unlocked.keys.wipe()
    assert unlocked.origin == "prompt" and len(asked) == 1 and len(questions) == 1
    assert any("does not open" in line for line in log)
    assert fake.entries[("SEDSLaunchCore", name)] == GOOD
    assert not any(GOOD in line or OTHER in line for line in log + questions)


def test_wrong_stored_passphrase_declined_or_no_tty(keyfile: Path) -> None:
    fake = MemoryFake()
    name = ks.account(kf.load_document(keyfile))
    fake.entries[("SEDSLaunchCore", name)] = OTHER
    source, _ = prompting(GOOD)
    ks.unlock(keyfile, source, store_with(fake), log=Logs(), confirm=lambda q: "n").keys.wipe()
    assert fake.entries[("SEDSLaunchCore", name)] == OTHER
    # Without a terminal there is nobody to ask: a clear error, entry unchanged.
    source, _ = prompting(tty=False)
    with pytest.raises(kf.KeyFileError, match="no terminal"):
        ks.unlock(keyfile, source, store_with(fake), log=Logs(), confirm=lambda q: "y")
    assert fake.entries[("SEDSLaunchCore", name)] == OTHER


def test_wrong_typed_passphrase_never_stored(keyfile: Path) -> None:
    fake = MemoryFake()
    name = ks.account(kf.load_document(keyfile))
    fake.entries[("SEDSLaunchCore", name)] = OTHER
    source, _ = prompting(THIRD)
    with pytest.raises(kf.KeyFileError, match="wrong passphrase"):
        ks.unlock(keyfile, source, store_with(fake), log=Logs(), confirm=lambda q: "y")
    assert fake.entries[("SEDSLaunchCore", name)] == OTHER


# ---------------------------------------------------------------------------
# The command-line tools, with a file-backed fake store
# ---------------------------------------------------------------------------

@pytest.fixture
def fake_store(tmp_path: Path, monkeypatch) -> Path:
    path = tmp_path / "fake-keyring.json"
    monkeypatch.setenv("PYTHON_KEYRING_BACKEND", "fake_keyring_backend.FileFake")
    monkeypatch.setenv("FAKE_KEYRING_FILE", str(path))
    return path


def stored(path: Path) -> dict:
    return json.loads(path.read_text()) if path.exists() else {}


def run(tool: str, *args: str, stdin: str = "", extra_env: dict = None) -> subprocess.CompletedProcess:
    env = dict(os.environ, LAUNCHCORE_NO_VENV="1",
               PYTHONPATH=os.pathsep.join(filter(None, [str(HERE), os.environ.get("PYTHONPATH")])))
    for name in (kf.ENV_PASSPHRASE, kf.ENV_PASSPHRASE_FD, kf.ENV_PASSPHRASE_FILE):
        env.pop(name, None)
    env.update(extra_env or {})
    return subprocess.run([sys.executable, str(ROOT / "tools" / tool), *args], capture_output=True, text=True,
                          env=env, input=stdin, cwd=ROOT)


def passfile(tmp_path: Path, text: str, name: str = "pass") -> Path:
    path = tmp_path / name
    path.write_text(text + "\n")
    path.chmod(0o600)
    return path


def test_cli_remember_info_forget(keyfile: Path, tmp_path: Path, fake_store: Path) -> None:
    key = str(keyfile)
    info = run("launchcore_keys.py", "info", "--key-file", key)
    assert info.returncode == 0 and "passphrase in OS password store: no" in info.stdout

    wrong = run("launchcore_keys.py", "remember", "--key-file", key,
                "--passphrase-file", str(passfile(tmp_path, OTHER, "wrong")))
    assert wrong.returncode == 1 and "wrong passphrase" in wrong.stderr and stored(fake_store) == {}

    ok = run("launchcore_keys.py", "remember", "--key-file", key, "--passphrase-file", str(passfile(tmp_path, GOOD)))
    assert ok.returncode == 0, ok.stderr
    name = ks.account(kf.load_document(keyfile))
    assert stored(fake_store) == {f"SEDSLaunchCore\n{name}": GOOD}

    info = run("launchcore_keys.py", "info", "--key-file", key)
    assert "passphrase in OS password store: yes" in info.stdout
    verify = run("launchcore_keys.py", "info", "--key-file", key, "--verify")  # no prompt: from the store
    assert verify.returncode == 0 and "passphrase OK" in verify.stdout, verify.stderr
    off = run("launchcore_keys.py", "info", "--key-file", key, "--no-keyring")
    assert "not checked" in off.stdout
    for result in (ok, info, verify, off):
        assert GOOD not in result.stdout + result.stderr

    gone = run("launchcore_keys.py", "forget", "--key-file", key)
    assert gone.returncode == 0 and "removed" in gone.stdout and stored(fake_store) == {}
    again = run("launchcore_keys.py", "forget", "--key-file", key)
    assert again.returncode == 0 and "no passphrase" in again.stdout


def test_cli_no_keyring_ignores_store(keyfile: Path, fake_store: Path) -> None:
    name = ks.account(kf.load_document(keyfile))
    fake_store.write_text(json.dumps({f"SEDSLaunchCore\n{name}": GOOD}))
    out = run("launchcore_keys.py", "public", "--key-file", str(keyfile), "--no-keyring")
    assert out.returncode == 1 and "no terminal" in out.stderr
    out = run("launchcore_keys.py", "public", "--key-file", str(keyfile), extra_env={"LAUNCHCORE_NO_KEYRING": "1"})
    assert out.returncode == 1 and "no terminal" in out.stderr
    out = run("launchcore_keys.py", "public", "--key-file", str(keyfile), "--output", "-")
    assert out.returncode == 0 and "ed25519:" in out.stdout


def test_cli_rekey_updates_entry(keyfile: Path, tmp_path: Path, fake_store: Path) -> None:
    name = ks.account(kf.load_document(keyfile))
    fake_store.write_text(json.dumps({f"SEDSLaunchCore\n{name}": GOOD}))
    out = run("launchcore_keys.py", "rekey", "--key-file", str(keyfile),
              "--new-passphrase-file", str(passfile(tmp_path, OTHER, "new")))
    assert out.returncode == 0, out.stderr
    assert "updated the passphrase stored" in out.stdout
    assert stored(fake_store) == {f"SEDSLaunchCore\n{name}": OTHER}
    with kf.decrypt(kf.load_document(keyfile), OTHER):
        pass
    for text in (GOOD, OTHER):
        assert text not in out.stdout + out.stderr


def test_cli_rekey_never_creates_entry(keyfile: Path, tmp_path: Path, fake_store: Path) -> None:
    out = run("launchcore_keys.py", "rekey", "--key-file", str(keyfile),
              "--passphrase-file", str(passfile(tmp_path, GOOD)),
              "--new-passphrase-file", str(passfile(tmp_path, OTHER, "new")))
    assert out.returncode == 0, out.stderr
    assert stored(fake_store) == {}


def test_cli_remember_refuses_without_store(keyfile: Path, tmp_path: Path) -> None:
    # conftest selects keyring's fail backend: nothing usable.
    out = run("launchcore_keys.py", "remember", "--key-file", str(keyfile),
              "--passphrase-file", str(passfile(tmp_path, GOOD)))
    assert out.returncode == 1 and "cannot remember" in out.stderr and "no OS password store" in out.stderr
    info = run("launchcore_keys.py", "info", "--key-file", str(keyfile))
    assert info.returncode == 0 and "passphrase in OS password store: unknown" in info.stdout


def test_cli_plaintext_backend_refused(keyfile: Path, tmp_path: Path, monkeypatch) -> None:
    pytest.importorskip("keyrings.alt")
    monkeypatch.setenv("PYTHON_KEYRING_BACKEND", "keyrings.alt.file.PlaintextKeyring")
    out = run("launchcore_keys.py", "remember", "--key-file", str(keyfile),
              "--passphrase-file", str(passfile(tmp_path, GOOD)))
    assert out.returncode == 1 and "refusing" in out.stderr


def test_cli_sign_and_mkimage_use_store(keyfile: Path, tmp_path: Path, fake_store: Path) -> None:
    name = ks.account(kf.load_document(keyfile))
    fake_store.write_text(json.dumps({f"SEDSLaunchCore\n{name}": GOOD}))
    data = bytearray(512)
    struct.pack_into("<II", data, 0, 0x20010000, 0x08010201)
    (tmp_path / "app.bin").write_bytes(bytes(data))
    image = tmp_path / "app.img"
    common = ["--input", str(tmp_path / "app.bin"), "--slot-base", "0x08010000", "--vector-table", "0x08010200",
              "--version", "1.2.3", "--check-vectors", "off"]
    out = run("mkimage.py", *common, "--output", str(image), "--sign-key", str(keyfile))
    assert out.returncode == 0, out.stderr
    assert signing.parse_image(image.read_bytes()).signed
    unsigned = tmp_path / "plain.img"
    assert run("mkimage.py", *common, "--output", str(unsigned)).returncode == 0
    out = run("launchcore_sign.py", "image", "--key-file", str(keyfile), str(unsigned))
    assert out.returncode == 0, out.stderr
    assert signing.parse_image(unsigned.read_bytes()).signed
    out = run("launchcore_sign.py", "image", "--key-file", str(keyfile), "--no-keyring", "--resign", str(unsigned))
    assert out.returncode == 1 and "no terminal" in out.stderr


def test_flash_options_pass_no_keyring() -> None:
    import launchcore_flash as flash
    args = flash.make_parser().parse_args(["--profile", "p.json", "--no-keyring"])
    assert args.no_keyring is True
    assert flash.Options(stages=("app",)).no_keyring is False


# ---------------------------------------------------------------------------
# Offers through the tools, in-process with a scripted terminal
# ---------------------------------------------------------------------------

class Terminal:
    """sys.stdin stand-in: a terminal that answers questions in order."""

    def __init__(self, *answers: str):
        self.answers = list(answers)

    def isatty(self) -> bool:
        return True

    def readline(self) -> str:
        return self.answers.pop(0) + "\n"


@pytest.fixture
def scripted(monkeypatch, tmp_path: Path):
    """Fake store via keyring.get_keyring, scripted passphrase prompts and answers."""
    import functools
    import keyring
    import launchcore_keys as keys_tool
    fake = MemoryFake()
    monkeypatch.setattr(keyring, "get_keyring", lambda: fake)
    prompts = []
    original = kf.PassphraseSource

    def setup(passphrases, answers):
        queue = list(passphrases)
        monkeypatch.setattr(sys, "stdin", Terminal(*answers))
        monkeypatch.setattr(kf, "PassphraseSource", functools.partial(
            original, prompt=lambda q: prompts.append(q) or queue.pop(0), isatty=lambda: True))
        return keys_tool

    yield fake, setup, prompts


def test_keys_new_offers_and_writes_pub(scripted, tmp_path: Path, monkeypatch, capsys) -> None:
    fake, setup, _ = scripted
    monkeypatch.delenv(kf.ENV_PASSPHRASE, raising=False)
    keys_tool = setup([GOOD, GOOD], ["y"])
    key = tmp_path / "keys" / "team.lckey"
    assert keys_tool.main(["new", "--key-file", str(key), "--kdf-memory-mib", "64", "--kdf-iterations", "2"]) == 0
    document = kf.load_document(key)
    assert fake.entries == {("SEDSLaunchCore", ks.account(document)): GOOD}
    pub = tmp_path / "keys" / "team.pub"
    assert kf.parse_public_key_text(pub.read_text()).hex() == document["public"]["signing"]["public_key"]
    captured = capsys.readouterr()
    assert GOOD not in captured.out + captured.err and "Save this passphrase" in captured.err


def test_keys_rekey_offers_new_passphrase(scripted, keyfile: Path, monkeypatch) -> None:
    fake, setup, prompts = scripted
    monkeypatch.delenv(kf.ENV_PASSPHRASE, raising=False)
    keys_tool = setup([GOOD, OTHER, OTHER], ["y"])
    assert keys_tool.main(["rekey", "--key-file", str(keyfile)]) == 0
    # The old passphrase is not offered; the new one is, once.
    assert fake.entries == {("SEDSLaunchCore", ks.account(kf.load_document(keyfile))): OTHER}
    assert len(prompts) == 3


def test_keys_remember_clears_never(scripted, keyfile: Path, monkeypatch) -> None:
    fake, setup, _ = scripted
    name = ks.account(kf.load_document(keyfile))
    ks.Preferences().set_never(name, True)
    keys_tool = setup([GOOD], [])
    assert keys_tool.main(["remember", "--key-file", str(keyfile)]) == 0
    assert fake.entries == {("SEDSLaunchCore", name): GOOD} and not ks.Preferences().never(name)


def test_sign_tool_offers_after_prompt(scripted, keyfile: Path, tmp_path: Path, monkeypatch) -> None:
    fake, setup, _ = scripted
    monkeypatch.delenv(kf.ENV_PASSPHRASE, raising=False)
    setup([GOOD], ["y"])
    import launchcore_sign as sign_tool
    data = bytearray(512)
    struct.pack_into("<II", data, 0, 0x20010000, 0x08010201)
    (tmp_path / "app.bin").write_bytes(bytes(data))
    image = tmp_path / "app.img"
    assert run("mkimage.py", "--input", str(tmp_path / "app.bin"), "--slot-base", "0x08010000",
               "--vector-table", "0x08010200", "--version", "1.2.3", "--check-vectors", "off",
               "--output", str(image)).returncode == 0
    assert sign_tool.main(["image", "--key-file", str(keyfile), str(image)]) == 0
    assert signing.parse_image(image.read_bytes()).signed
    assert fake.entries == {("SEDSLaunchCore", ks.account(kf.load_document(keyfile))): GOOD}


# ---------------------------------------------------------------------------
# .pub paths
# ---------------------------------------------------------------------------

def test_cli_public_default_path_and_checks(keyfile: Path, tmp_path: Path) -> None:
    pw = str(passfile(tmp_path, GOOD))
    key = str(keyfile)
    document = kf.load_document(keyfile)
    out = run("launchcore_keys.py", "public", "--key-file", key, "--passphrase-file", pw)
    assert out.returncode == 0, out.stderr
    pub = keyfile.with_suffix(".pub")
    assert kf.parse_public_key_text(pub.read_text()).hex() == document["public"]["signing"]["public_key"]
    again = run("launchcore_keys.py", "public", "--key-file", key, "--passphrase-file", pw)
    assert again.returncode == 0 and again.stdout.startswith("unchanged")
    # A truncated name such as keys/seds-signing.p is refused (nothing written).
    typo = tmp_path / "test.p"
    bad = run("launchcore_keys.py", "public", "--key-file", key, "--passphrase-file", pw, "--output", str(typo))
    assert bad.returncode == 1 and "does not end in .pub" in bad.stderr and not typo.exists()
    ok = run("launchcore_keys.py", "public", "--key-file", key, "--passphrase-file", pw, "--output", str(typo),
             "--force-name")
    assert ok.returncode == 0 and typo.exists()
    # A .pub holding another key is not replaced without --force; both fingerprints are shown.
    other = tmp_path / "other.lckey"
    kf.create(other, GOOD, "", (), fast_kdf())
    clash = run("launchcore_keys.py", "public", "--key-file", str(other), "--passphrase-file", pw,
                "--output", str(pub))
    other_fp = kf.load_document(other)["public"]["signing"]["fingerprint"]
    assert clash.returncode == 1 and document["public"]["signing"]["fingerprint"] in clash.stderr
    assert other_fp in clash.stderr
    assert kf.parse_public_key_text(pub.read_text()).hex() == document["public"]["signing"]["public_key"]
    forced = run("launchcore_keys.py", "public", "--key-file", str(other), "--passphrase-file", pw,
                 "--output", str(pub), "--force")
    assert forced.returncode == 0 and other_fp.split(":")[1] in kf.fingerprint(kf.parse_public_key_text(pub.read_text()))


def test_cli_new_writes_pub_and_refuses_clash(tmp_path: Path) -> None:
    pw = str(passfile(tmp_path, GOOD))
    key = tmp_path / "k" / "fleet.lckey"
    fast = ["--kdf-memory-mib", "64", "--kdf-iterations", "2"]
    out = run("launchcore_keys.py", "new", "--key-file", str(key), "--passphrase-file", pw, *fast)
    assert out.returncode == 0, out.stderr
    pub = key.with_suffix(".pub")
    assert kf.parse_public_key_text(pub.read_text()).hex() == \
        kf.load_document(key)["public"]["signing"]["public_key"]
    second = tmp_path / "k" / "fleet2.lckey"
    pub.rename(second.with_suffix(".pub"))
    clash = run("launchcore_keys.py", "new", "--key-file", str(second), "--passphrase-file", pw, *fast)
    assert clash.returncode == 1 and "--force" in clash.stderr and not second.exists()
    forced = run("launchcore_keys.py", "new", "--key-file", str(second), "--passphrase-file", pw, "--force", *fast)
    assert forced.returncode == 0 and "replaced" in forced.stdout
