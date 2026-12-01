"""Remember key-file passphrases in the OS password store (optional).

The passphrase of a LaunchCore key file can be kept in the user's OS
password store so it is typed once (`launchcore_keys.py remember`), not on
every signing run:

    macOS     login Keychain
    Windows   Credential Manager
    Linux     Secret Service (GNOME Keyring, or KWallet's Secret Service
              interface) over D-Bus; it must be running and unlocked

Access goes through the `keyring` package (tools/requirements.txt). The
entry holds the passphrase only, never decrypted key material, under service
"SEDSLaunchCore" and an account named after the key file's signing key id
and fingerprint ("0x1a2b3c4d SHA256:..."): different key files never share
an entry, and renaming or moving a key file keeps finding it.

A passphrase is looked up in this order (open_keys / unlock):

    1. --passphrase-fd / --passphrase-file / $LAUNCHCORE_KEY_PASSPHRASE_FD /
       $LAUNCHCORE_KEY_PASSPHRASE_FILE / $LAUNCHCORE_KEY_PASSPHRASE
    2. the OS password store, when it holds an entry for this key
       (skipped with --no-keyring or LAUNCHCORE_NO_KEYRING=1)
    3. the terminal prompt

A stored passphrase that no longer opens the file (it was rekeyed on another
machine) is reported, the terminal prompt takes over, and the user is
offered to update the entry. When a passphrase typed at the prompt opens the
file and the store has no entry for it, the tools ask once whether to save it
("y", default "N", or "never" for that key, remembered in a small non-secret
preferences file: keyring.json in the LaunchCore config directory, see
config_dir()). Nothing is asked without a terminal, with --no-keyring, or
when no secure store exists. When there is no usable store (CI, SSH without a
session bus, WSL, a locked keychain, keyring's fail/null backends) the tools
print one note and prompt. Backends that are not an OS password store, i.e.
everything from `keyrings.alt` (plaintext or self-encrypted files, the
Windows registry, ...), are refused rather than used.

Stdlib only at import time; `keyring` is imported on first use.
"""

from __future__ import annotations

import json
import os
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Optional

import launchcore_keyfile as keyfile

SERVICE = "SEDSLaunchCore"
ENV_NO_KEYRING = "LAUNCHCORE_NO_KEYRING"
ENV_CONFIG_DIR = "LAUNCHCORE_CONFIG_DIR"
PREFERENCES_FILE = "keyring.json"

# keyrings.alt holds plaintext files, files encrypted under yet another
# password, the Windows registry and similar: none of them is an OS store.
REFUSED_MODULE_PREFIXES = ("keyrings.alt",)
NO_STORE_MODULES = ("keyring.backends.fail", "keyring.backends.null")
NO_STORE_REASON = ("no OS password store found (no Keychain, Credential Manager or Secret Service; "
                   "headless, SSH without a session bus, or WSL?)")
FRIENDLY_NAMES = {
    "keyring.backends.macOS.Keyring": "the macOS Keychain",
    "keyring.backends.Windows.WinVaultKeyring": "Windows Credential Manager",
    "keyring.backends.SecretService.Keyring": "the Secret Service (GNOME Keyring / KWallet)",
    "keyring.backends.libsecret.Keyring": "the Secret Service (libsecret)",
    "keyring.backends.kwallet.DBusKeyring": "KWallet",
    "keyring.backends.kwallet.DBusKeyringKWallet4": "KWallet",
}


class StoreUnavailable(Exception):
    """No usable OS password store; the message says why (never a secret)."""


class StoreError(keyfile.KeyFileError):
    """Storing or removing an entry failed; shown to the user verbatim."""


def _note(message: str) -> None:
    print(f"note: {message}", file=sys.stderr, flush=True)


def ask(question: str) -> str:
    """A yes/no question on stderr (stdout may be a .pub being written)."""
    sys.stderr.write(question)
    sys.stderr.flush()
    line = sys.stdin.readline()
    if not line:
        raise EOFError
    return line


def config_dir(env: Optional[dict] = None) -> Path:
    """Per-user LaunchCore configuration directory ($LAUNCHCORE_CONFIG_DIR,
    else %APPDATA%\\LaunchCore, ~/Library/Application Support/LaunchCore or
    $XDG_CONFIG_HOME/launchcore)."""
    env = os.environ if env is None else env
    if env.get(ENV_CONFIG_DIR):
        return Path(env[ENV_CONFIG_DIR]).expanduser()
    home = Path.home()
    if os.name == "nt":
        return Path(env.get("APPDATA") or home / "AppData" / "Roaming") / "LaunchCore"
    if sys.platform == "darwin":
        return home / "Library" / "Application Support" / "LaunchCore"
    return Path(env.get("XDG_CONFIG_HOME") or home / ".config") / "launchcore"


class Preferences:
    """Non-secret per-user choices: the store accounts (key id and
    fingerprint) the user answered "never" for. Unreadable or unwritable
    preferences only mean being asked again."""

    def __init__(self, path: Optional[Path] = None, log: Callable[[str], None] = _note):
        self.path = path if path is not None else config_dir() / PREFERENCES_FILE
        self.log = log

    def _load(self) -> dict:
        try:
            data = json.loads(self.path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return {}
        return data if isinstance(data, dict) else {}

    def never(self, name: str) -> bool:
        return name in self._load().get("never_offer", [])

    def set_never(self, name: str, value: bool) -> None:
        data = self._load()
        names = [n for n in data.get("never_offer", []) if isinstance(n, str) and n != name]
        if value:
            names.append(name)
        if names == data.get("never_offer", []):
            return
        data["never_offer"] = sorted(names)
        try:
            self.path.parent.mkdir(parents=True, exist_ok=True)
            tmp = self.path.with_name(f".{self.path.name}.tmp-{os.getpid()}")
            tmp.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n", encoding="utf-8")
            os.replace(tmp, self.path)
        except OSError as error:
            self.log(f"could not save {self.path} ({error.__class__.__name__}); you may be asked again")


def account(document: dict) -> str:
    """The store account for a key file: its signing key id and fingerprint."""
    signing = document["public"]["signing"]
    return f"{signing['key_id']} {signing['fingerprint']}"


def disabled(no_keyring: bool = False, env: Optional[dict] = None) -> bool:
    env = os.environ if env is None else env
    return bool(no_keyring) or env.get(ENV_NO_KEYRING, "").strip() not in ("", "0")


def has_explicit_passphrase(fd: Optional[int] = None, file: Optional[Path] = None,
                            env: Optional[dict] = None) -> bool:
    """True when an explicit source (option or environment) gives the passphrase."""
    source = keyfile.PassphraseSource(fd=fd, file=file, env=dict(os.environ if env is None else env))
    return not source.is_interactive()


def _qualname(backend) -> str:
    kind = backend if isinstance(backend, type) else type(backend)
    return f"{kind.__module__}.{kind.__qualname__}"


def describe(backend) -> str:
    name = FRIENDLY_NAMES.get(_qualname(backend))
    if name:
        return name
    return str(getattr(backend, "name", None) or type(backend).__name__)


def select_backend(backend):
    """The backend to use, or StoreUnavailable. Unwraps keyring's chainer
    (taking its best acceptable member) and refuses non-OS backends."""
    qualname = _qualname(backend)
    module = qualname.rsplit(".", 1)[0]
    if module == "keyring.backends.chainer":
        refused = []
        for member in list(getattr(backend, "backends", ()) or ()):
            try:
                return select_backend(member)
            except StoreUnavailable as error:
                refused.append(str(error))
        raise StoreUnavailable(next((r for r in refused if r.startswith("refusing")), NO_STORE_REASON))
    if module.startswith(REFUSED_MODULE_PREFIXES):
        raise StoreUnavailable(f"refusing {qualname}: it is not an OS password store "
                               "(keyrings.alt backends keep secrets in files or the registry)")
    if module in NO_STORE_MODULES:
        raise StoreUnavailable(NO_STORE_REASON)
    return backend


def load_default_backend():
    """keyring's choice for this machine (PYTHON_KEYRING_BACKEND and
    keyringrc.cfg apply), before select_backend()."""
    try:
        import keyring
    except ImportError as error:
        raise StoreUnavailable("the 'keyring' package is not installed (tools/requirements.txt)") from error
    try:
        return keyring.get_keyring()
    except Exception as error:  # a broken backend must never stop signing
        raise StoreUnavailable(f"keyring could not start ({error.__class__.__name__})") from error


class PasswordStore:
    """The OS password store, resolved lazily. Every failure turns into
    'unavailable' with a reason; nothing here raises on lookups."""

    def __init__(self, backend=None, *, loader: Callable = load_default_backend,
                 log: Callable[[str], None] = _note):
        self._raw = backend
        self._loader = loader
        self._backend = None
        self._resolved = False
        self._reason: Optional[str] = None
        self._noted = False
        self.log = log

    def _get(self):
        if not self._resolved:
            self._resolved = True
            try:
                self._backend = select_backend(self._raw if self._raw is not None else self._loader())
            except StoreUnavailable as error:
                self._backend, self._reason = None, str(error)
        return self._backend

    def _failed(self, error: BaseException, doing: str) -> None:
        name = self.name
        self._backend = None
        locked = "Locked" in error.__class__.__name__
        self._reason = (f"{name} is locked" if locked else
                        f"{name} failed while {doing} ({error.__class__.__name__}); is it unlocked, "
                        "and is there a desktop session?")

    @property
    def available(self) -> bool:
        return self._get() is not None

    @property
    def reason(self) -> str:
        self._get()
        return self._reason or ""

    @property
    def name(self) -> str:
        backend = self._get()
        return describe(backend) if backend is not None else "the OS password store"

    def note_unavailable(self) -> None:
        """One line, once per run, before falling back to the prompt."""
        if not self._noted and not self.available:
            self._noted = True
            self.log(f"OS password store not used: {self.reason}; asking for the passphrase")

    def get(self, name: str) -> Optional[str]:
        backend = self._get()
        if backend is None:
            return None
        try:
            value = backend.get_password(SERVICE, name)
        except Exception as error:
            self._failed(error, "reading")
            return None
        return value or None

    def contains(self, name: str) -> Optional[bool]:
        """True/False, or None when the store cannot be asked."""
        value = self.get(name)
        if value is not None:
            return True
        return False if self.available else None

    def set(self, name: str, passphrase: str) -> None:
        backend = self._get()
        if backend is None:
            raise StoreError(f"cannot use the OS password store: {self.reason}")
        try:
            backend.set_password(SERVICE, name, passphrase)
        except Exception as error:
            self._failed(error, "storing")
            raise StoreError(f"could not store the passphrase: {self.reason}") from None

    def delete(self, name: str) -> bool:
        """Remove the entry; False when there was none."""
        present = self.contains(name)
        if present is None:
            raise StoreError(f"cannot use the OS password store: {self.reason}")
        if not present:
            return False
        try:
            self._backend.delete_password(SERVICE, name)
        except Exception as error:
            self._failed(error, "removing")
            raise StoreError(f"could not remove the stored passphrase: {self.reason}") from None
        return True


def store_for(no_keyring: bool = False, env: Optional[dict] = None, **kwargs) -> Optional[PasswordStore]:
    """The store the tools consult, or None when disabled."""
    return None if disabled(no_keyring, env) else PasswordStore(**kwargs)


@dataclass
class Unlocked:
    document: dict
    keys: "keyfile.Keys"
    passphrase: str
    origin: str  # "explicit", "store" or "prompt"

    @property
    def account(self) -> str:
        return account(self.document)


def _yes(answer: str) -> bool:
    return answer.strip().lower() in ("y", "yes")


def offer_to_remember(store: Optional[PasswordStore], document: dict, passphrase: str, *,
                      confirm: Callable[[str], str] = ask, log: Callable[[str], None] = _note,
                      preferences: Optional[Preferences] = None) -> bool:
    """Ask whether to save a passphrase that just opened (or created) this
    key file. The caller checks there is a terminal. Returns True if saved."""
    if store is None or not store.available:
        return False
    name = account(document)
    key_id = document["public"]["signing"]["key_id"]
    preferences = preferences if preferences is not None else Preferences(log=log)
    if preferences.never(name) or store.contains(name) is not False:
        return False
    try:
        answer = confirm(f"Save this passphrase in {store.name} so you don't have to type it again? "
                         "[y/N/never] ").strip().lower()
    except EOFError:
        return False
    if answer in ("y", "yes"):
        try:
            store.set(name, passphrase)
        except StoreError as error:
            log(str(error))
            return False
        log(f"saved in {store.name} for key {key_id}; `launchcore_keys.py forget` removes it")
        return True
    if answer == "never":
        preferences.set_never(name, True)
        log(f"will not offer again for key {key_id} (`launchcore_keys.py remember` still saves it)")
    return False


def unlock(path: Path, source: "keyfile.PassphraseSource", store: Optional[PasswordStore], *,
           what: Optional[str] = None, confirm: Callable[[str], str] = ask,
           log: Callable[[str], None] = _note, offer: bool = True,
           preferences: Optional[Preferences] = None) -> Unlocked:
    """Decrypt a key file, taking the passphrase from the explicit source,
    else the OS store, else the terminal (see the module docstring)."""
    document = keyfile.load_document(path)
    prompt = what or f"Passphrase for {path.name}"
    if not source.is_interactive():
        passphrase = source.read(prompt)
        return Unlocked(document, keyfile.decrypt(document, passphrase), passphrase, "explicit")
    name = account(document)
    key_id = document["public"]["signing"]["key_id"]
    stale = False
    if store is not None:
        stored = store.get(name)
        if stored is not None:
            try:
                keys = keyfile.decrypt(document, stored)
            except keyfile.KeyFileError:
                stale = True
                log(f"the passphrase stored in {store.name} for key {key_id} does not open {path.name} "
                    "(was the file rekeyed elsewhere?); asking instead")
            else:
                log(f"using the passphrase for key {key_id} from {store.name}")
                return Unlocked(document, keys, stored, "store")
        else:
            store.note_unavailable()
    passphrase = source.read(prompt)
    keys = keyfile.decrypt(document, passphrase)
    # The prompted passphrase opened the file, so the public section (and
    # with it the account name) is authenticated now.
    if stale and store is not None and source.isatty():
        try:
            if _yes(confirm(f"Update the passphrase stored in {store.name} for key {key_id}? [y/N] ")):
                store.set(name, passphrase)
                log(f"updated the stored passphrase for key {key_id}")
        except StoreError as error:
            log(str(error))
        except EOFError:
            pass
    elif offer and store is not None and source.isatty():
        offer_to_remember(store, document, passphrase, confirm=confirm, log=log, preferences=preferences)
    return Unlocked(document, keys, passphrase, "prompt")


def open_keys(path: Path, source: "keyfile.PassphraseSource", store: Optional[PasswordStore],
              **kwargs) -> "keyfile.Keys":
    """Like keyfile.open_keys, with the OS password store as step 2."""
    return unlock(path, source, store, **kwargs).keys
