"""Passphrase-encrypted LaunchCore key files (*.lckey).

A key file holds the Ed25519 signing key, and optionally named 32-byte
secrets (for example a vehicle's SEDSnet end-to-end key), encrypted under a
passphrase. It is meant to be committed to the board repository: without the
passphrase it is an opaque blob, and every field outside the ciphertext is
authenticated, so tampering is detected.

Format (JSON, version 1):

    {
      "format": "launchcore-keyfile", "version": 1,
      "label": "<free text>", "created": "<UTC ISO 8601>",
      "kdf": {"name": "argon2id", "version": 19, "memory_kib": 262144,
              "iterations": 3, "parallelism": 4, "salt": "<base64, 32 bytes>"}
         or {"name": "scrypt", "log2_n": 18, "r": 8, "p": 1, "salt": "..."},
      "cipher": {"name": "chacha20-poly1305", "nonce": "<base64, 12 bytes>"},
      "public": {"signing": {"algorithm": "ed25519", "public_key": "<hex>",
                             "key_id": "0x........", "fingerprint": "SHA256:..."},
                 "secrets": ["e2e", ...]},
      "ciphertext": "<base64>"
    }

key = KDF(passphrase, salt, params) (32 bytes); ciphertext =
ChaCha20-Poly1305(key, nonce, plaintext, aad), where aad is the canonical JSON
(sorted keys, no spaces) of every field except "ciphertext". The plaintext is
JSON {"signing": {"ed25519_seed": "<hex>"}, "secrets": {"<name>": "<hex>"}}.
There is no separate password hash: a wrong passphrase and a modified file
both fail the AEAD tag check. Each rekey uses a fresh salt and nonce.

Plaintext keys exist only in memory; nothing here writes them to disk.
"""

from __future__ import annotations

import base64
import datetime
import getpass
import hashlib
import json
import math
import os
import re
import secrets as _secrets
import stat
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Optional

FORMAT = "launchcore-keyfile"
VERSION = 1
SUFFIX = ".lckey"
SALT_BYTES = 32
NONCE_BYTES = 12
SECRET_BYTES = 32
SECRET_NAME = re.compile(r"^[a-z][a-z0-9_-]{0,31}$")

# Strong defaults (~1 s and 256 MiB on a 2024 laptop) and the floor below
# which files are neither written nor read.
ARGON2_DEFAULT = {"memory_kib": 256 * 1024, "iterations": 3, "parallelism": 4}
ARGON2_MINIMUM = {"memory_kib": 64 * 1024, "iterations": 2, "parallelism": 1}
ARGON2_MAXIMUM_MEMORY_KIB = 4 * 1024 * 1024
SCRYPT_DEFAULT = {"log2_n": 18, "r": 8, "p": 1}       # 256 MiB
SCRYPT_MINIMUM_LOG2_N = 17                             # 128 MiB
SCRYPT_MAXIMUM_LOG2_N = 22

PASSPHRASE_MIN_WORDS = 5
PASSPHRASE_MIN_CHARS = 20
PASSPHRASE_MIN_BITS = 80

ENV_PASSPHRASE = "LAUNCHCORE_KEY_PASSPHRASE"
ENV_PASSPHRASE_FILE = "LAUNCHCORE_KEY_PASSPHRASE_FILE"
ENV_PASSPHRASE_FD = "LAUNCHCORE_KEY_PASSPHRASE_FD"


class KeyFileError(RuntimeError):
    """Shown to the user verbatim; never contains key material."""


# ---------------------------------------------------------------------------
# Crypto backends (imported lazily so stdlib-only commands work without them)
# ---------------------------------------------------------------------------

def _crypto():
    try:
        from cryptography.hazmat.primitives.asymmetric import ed25519
        from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
        from cryptography.hazmat.primitives import serialization
        from cryptography.exceptions import InvalidTag
    except ImportError as error:
        raise KeyFileError("the 'cryptography' package is required (tools/requirements.txt)") from error
    return ed25519, ChaCha20Poly1305, serialization, InvalidTag


def argon2_available() -> bool:
    try:
        import argon2.low_level  # noqa: F401
        return True
    except ImportError:
        pass
    try:
        from cryptography.hazmat.primitives.kdf.argon2 import Argon2id  # noqa: F401
        return True
    except ImportError:
        return False


def _argon2id(passphrase: bytes, salt: bytes, params: dict) -> bytes:
    try:
        from argon2.low_level import Type, hash_secret_raw
        return hash_secret_raw(passphrase, salt, time_cost=params["iterations"],
                               memory_cost=params["memory_kib"], parallelism=params["parallelism"],
                               hash_len=32, type=Type.ID, version=params.get("version", 19))
    except ImportError:
        pass
    try:
        from cryptography.hazmat.primitives.kdf.argon2 import Argon2id
    except ImportError as error:
        raise KeyFileError("this key file uses Argon2id: install argon2-cffi (tools/requirements.txt)") from error
    if params.get("version", 19) != 19:
        raise KeyFileError("unsupported Argon2 version")
    return Argon2id(salt=salt, length=32, iterations=params["iterations"], lanes=params["parallelism"],
                    memory_cost=params["memory_kib"]).derive(passphrase)


def _scrypt(passphrase: bytes, salt: bytes, params: dict) -> bytes:
    n = 1 << params["log2_n"]
    return hashlib.scrypt(passphrase, salt=salt, n=n, r=params["r"], p=params["p"],
                          maxmem=2 * 128 * params["r"] * n + (64 << 20), dklen=32)


def check_kdf_params(kdf: dict) -> None:
    """Refuse parameters below the documented floor (or absurdly high)."""
    name = kdf.get("name")
    if name == "argon2id":
        for key in ("memory_kib", "iterations", "parallelism"):
            if not isinstance(kdf.get(key), int) or kdf[key] < ARGON2_MINIMUM[key]:
                raise KeyFileError(f"Argon2id {key} below the minimum {ARGON2_MINIMUM[key]}; "
                                   "rekey the file with stronger parameters")
        if kdf["memory_kib"] > ARGON2_MAXIMUM_MEMORY_KIB or kdf["parallelism"] > 64 or kdf["iterations"] > 64:
            raise KeyFileError("Argon2id parameters out of range")
    elif name == "scrypt":
        log2_n = kdf.get("log2_n")
        if not isinstance(log2_n, int) or not SCRYPT_MINIMUM_LOG2_N <= log2_n <= SCRYPT_MAXIMUM_LOG2_N:
            raise KeyFileError(f"scrypt log2_n must be {SCRYPT_MINIMUM_LOG2_N}..{SCRYPT_MAXIMUM_LOG2_N}")
        if kdf.get("r") not in range(8, 33) or kdf.get("p") not in range(1, 17):
            raise KeyFileError("scrypt r/p out of range")
    else:
        raise KeyFileError(f"unknown KDF {name!r}")
    salt = _b64decode(kdf.get("salt", ""), "kdf salt")
    if len(salt) != SALT_BYTES:
        raise KeyFileError("kdf salt must be 32 bytes")


def derive_key(passphrase: str, kdf: dict) -> bytes:
    check_kdf_params(kdf)
    salt = _b64decode(kdf["salt"], "kdf salt")
    secret = passphrase.encode("utf-8")
    if kdf["name"] == "argon2id":
        return _argon2id(secret, salt, kdf)
    return _scrypt(secret, salt, kdf)


def new_kdf(kind: Optional[str] = None, memory_mib: Optional[int] = None,
            iterations: Optional[int] = None) -> dict:
    """KDF parameters for a new file: Argon2id when available, else scrypt."""
    if kind is None:
        kind = "argon2id" if argon2_available() else "scrypt"
    salt = _b64encode(_secrets.token_bytes(SALT_BYTES))
    if kind == "argon2id":
        params = dict(ARGON2_DEFAULT)
        if memory_mib is not None:
            params["memory_kib"] = memory_mib * 1024
        if iterations is not None:
            params["iterations"] = iterations
        kdf = {"name": "argon2id", "version": 19, **params, "salt": salt}
    elif kind == "scrypt":
        params = dict(SCRYPT_DEFAULT)
        if memory_mib is not None:
            params["log2_n"] = max(1, (memory_mib * 1024 * 1024 // (128 * params["r"]))).bit_length() - 1
        kdf = {"name": "scrypt", **params, "salt": salt}
    else:
        raise KeyFileError(f"unknown KDF {kind!r}")
    check_kdf_params(kdf)
    return kdf


# ---------------------------------------------------------------------------
# Passphrases
# ---------------------------------------------------------------------------

def passphrase_problem(passphrase: str) -> Optional[str]:
    """None when the passphrase meets the policy, else why not.

    Accepted: at least 5 words of 3+ letters (diceware style, ~64 bits or more
    from a 7776-word list), or at least 20 characters whose estimated entropy
    (character classes x length, discounted for repeats) reaches 80 bits.
    This is a floor that stops obvious mistakes, not a strength guarantee:
    generate passphrases with dice or a password manager.
    """
    if passphrase != passphrase.strip():
        return "leading or trailing whitespace is not allowed"
    words = [w for w in re.split(r"[\s\-_.,;:+/]+", passphrase) if w]
    if words and all(w.isalpha() for w in words):
        # Short words ("in", "a") are allowed but don't count towards the
        # minimum; only distinct words of 3+ letters do.
        long_words = [w.lower() for w in words if len(w) >= 3]
        if len(long_words) >= PASSPHRASE_MIN_WORDS:
            if len(set(long_words)) < len(long_words):
                return "repeated words"
            return None
    if re.fullmatch(r"[A-Za-z]+(?:[\s\-_.,;:+/]+[A-Za-z]+)*", passphrase):
        # Only words: judged as a word passphrase (about 12.9 bits per
        # diceware word), not by its character count.
        return f"use at least {PASSPHRASE_MIN_WORDS} random words of 3+ letters"
    if len(passphrase) < PASSPHRASE_MIN_CHARS:
        return (f"use at least {PASSPHRASE_MIN_WORDS} random words or {PASSPHRASE_MIN_CHARS} random "
                "characters")
    bits = estimate_bits(passphrase)
    if bits < PASSPHRASE_MIN_BITS:
        return f"too predictable (estimated {bits:.0f} bits, need {PASSPHRASE_MIN_BITS})"
    return None


def estimate_bits(passphrase: str) -> float:
    pool = 0
    if re.search(r"[a-z]", passphrase):
        pool += 26
    if re.search(r"[A-Z]", passphrase):
        pool += 26
    if re.search(r"[0-9]", passphrase):
        pool += 10
    if re.search(r"[^A-Za-z0-9]", passphrase):
        pool += 33
    # Count each distinct character once more than its repeats are worth.
    distinct = len(set(passphrase))
    effective = distinct + (len(passphrase) - distinct) * 0.25
    # Runs like "aaaa" or "1234" add little.
    runs = sum(1 for a, b in zip(passphrase, passphrase[1:]) if abs(ord(a) - ord(b)) <= 1)
    effective -= runs * 0.5
    return max(0.0, effective) * math.log2(max(pool, 2))


@dataclass
class PassphraseSource:
    """Where the passphrase comes from, in priority order: explicit fd, file,
    environment fd, environment file, environment variable, TTY prompt."""
    fd: Optional[int] = None
    file: Optional[Path] = None
    env: dict = field(default_factory=lambda: dict(os.environ))
    prompt: Callable[[str], str] = getpass.getpass
    isatty: Callable[[], bool] = lambda: sys.stdin.isatty()

    def read(self, what: str = "Passphrase") -> str:
        value = self._non_interactive()
        if value is not None:
            return value
        if not self.isatty():
            raise KeyFileError(f"no terminal to ask for the passphrase; pass --passphrase-fd or set "
                               f"{ENV_PASSPHRASE_FD} / {ENV_PASSPHRASE_FILE} (see docs/key_management.md)")
        return self.prompt(f"{what}: ")

    def is_interactive(self) -> bool:
        return self._non_interactive_source() is None

    def _non_interactive_source(self):
        if self.fd is not None:
            return ("fd", self.fd)
        if self.file is not None:
            return ("file", self.file)
        if self.env.get(ENV_PASSPHRASE_FD):
            return ("fd", int(self.env[ENV_PASSPHRASE_FD]))
        if self.env.get(ENV_PASSPHRASE_FILE):
            return ("file", Path(self.env[ENV_PASSPHRASE_FILE]))
        if self.env.get(ENV_PASSPHRASE) is not None:
            return ("env", None)
        return None

    def _non_interactive(self) -> Optional[str]:
        source = self._non_interactive_source()
        if source is None:
            return None
        kind, where = source
        if kind == "fd":
            with os.fdopen(os.dup(where), "rb") as handle:
                data = handle.readline()
        elif kind == "file":
            path = Path(where)
            if os.name == "posix" and path.stat().st_mode & (stat.S_IRWXG | stat.S_IRWXO):
                raise KeyFileError(f"{path} is readable by group/others; chmod 600 it")
            data = path.read_bytes()
        else:
            return self.env[ENV_PASSPHRASE]
        return data.decode("utf-8").rstrip("\r\n")


def read_new_passphrase(source: PassphraseSource, check: Callable[[str], Optional[str]] = passphrase_problem) -> str:
    """A new passphrase: prompted twice on a terminal, checked against the policy."""
    if source.is_interactive():
        first = source.read("New passphrase")
        problem = check(first)
        if problem:
            raise KeyFileError(f"passphrase rejected: {problem}")
        if source.read("Repeat the new passphrase") != first:
            raise KeyFileError("the passphrases do not match")
        return first
    value = source.read()
    problem = check(value)
    if problem:
        raise KeyFileError(f"passphrase rejected: {problem}")
    return value


# ---------------------------------------------------------------------------
# Key file
# ---------------------------------------------------------------------------

def _b64encode(data: bytes) -> str:
    return base64.b64encode(data).decode("ascii")


def _b64decode(text: str, what: str) -> bytes:
    try:
        return base64.b64decode(text, validate=True)
    except (ValueError, TypeError) as error:
        raise KeyFileError(f"malformed {what}") from error


def key_id(public_key: bytes) -> int:
    """First four bytes of SHA-256(public key), little endian (as the bootloader)."""
    return int.from_bytes(hashlib.sha256(public_key).digest()[:4], "little")


def fingerprint(public_key: bytes) -> str:
    return "SHA256:" + hashlib.sha256(public_key).hexdigest()[:32]


def secret_fingerprint(name: str, value: bytes) -> str:
    """Identifies a secret without revealing it (domain-separated hash)."""
    return "SHA256:" + hashlib.sha256(b"launchcore-secret\0" + name.encode() + b"\0" + value).hexdigest()[:16]


def _aad(document: dict) -> bytes:
    header = {k: v for k, v in document.items() if k != "ciphertext"}
    return json.dumps(header, sort_keys=True, separators=(",", ":")).encode("utf-8")


class Keys:
    """Decrypted key material (in memory only). Use as a context manager so
    the secret buffers are overwritten when done (best effort in Python)."""

    def __init__(self, seed: bytearray, secrets: dict, label: str):
        self._seed = seed
        self._secrets = secrets
        self.label = label

    def __enter__(self) -> "Keys":
        return self

    def __exit__(self, *exc) -> None:
        self.wipe()

    def wipe(self) -> None:
        for buffer in [self._seed, *self._secrets.values()]:
            for i in range(len(buffer)):
                buffer[i] = 0

    def __repr__(self) -> str:  # never show key material
        return f"<launchcore Keys {self.label!r} key_id=0x{self.key_id:08x}>"

    @property
    def public_key(self) -> bytes:
        ed25519, _, serialization, _ = _crypto()
        private = ed25519.Ed25519PrivateKey.from_private_bytes(bytes(self._seed))
        return private.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)

    @property
    def key_id(self) -> int:
        return key_id(self.public_key)

    def sign(self, message: bytes) -> bytes:
        ed25519, _, _, _ = _crypto()
        return ed25519.Ed25519PrivateKey.from_private_bytes(bytes(self._seed)).sign(message)

    def secret_names(self) -> list[str]:
        return sorted(self._secrets)

    def secret(self, name: str) -> bytes:
        if name not in self._secrets:
            raise KeyFileError(f"the key file has no secret named {name!r} "
                               f"(it has: {', '.join(self.secret_names()) or 'none'})")
        return bytes(self._secrets[name])


def _plaintext(seed: bytes, secrets: dict) -> bytes:
    return json.dumps({"signing": {"ed25519_seed": bytes(seed).hex()},
                       "secrets": {name: bytes(value).hex() for name, value in sorted(secrets.items())}},
                      sort_keys=True).encode("utf-8")


def _document(seed: bytes, secrets: dict, label: str, passphrase: str, kdf: dict, created: str) -> dict:
    ed25519, ChaCha20Poly1305, serialization, _ = _crypto()
    public = ed25519.Ed25519PrivateKey.from_private_bytes(bytes(seed)).public_key().public_bytes(
        serialization.Encoding.Raw, serialization.PublicFormat.Raw)
    document = {
        "format": FORMAT,
        "version": VERSION,
        "label": label,
        "created": created,
        "kdf": kdf,
        "cipher": {"name": "chacha20-poly1305", "nonce": _b64encode(_secrets.token_bytes(NONCE_BYTES))},
        "public": {
            "signing": {"algorithm": "ed25519", "public_key": public.hex(),
                        "key_id": f"0x{key_id(public):08x}", "fingerprint": fingerprint(public)},
            "secrets": sorted(secrets),
        },
    }
    key = derive_key(passphrase, kdf)
    nonce = _b64decode(document["cipher"]["nonce"], "nonce")
    document["ciphertext"] = _b64encode(ChaCha20Poly1305(key).encrypt(nonce, _plaintext(seed, secrets), _aad(document)))
    return document


def write_document(path: Path, document: dict, overwrite: bool = False) -> None:
    """Write atomically with mode 600. The file is ciphertext, but there is
    no reason for others to read it."""
    data = (json.dumps(document, indent=2, sort_keys=True) + "\n").encode("utf-8")
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(f".{path.name}.tmp-{os.getpid()}")
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
        if overwrite:
            os.replace(tmp, path)
        else:
            os.link(tmp, path)  # fails if path exists
            os.unlink(tmp)
    except FileExistsError as error:
        os.unlink(tmp)
        raise KeyFileError(f"{path} already exists; refusing to overwrite a key file") from error
    except BaseException:
        if tmp.exists():
            os.unlink(tmp)
        raise


def create(path: Path, passphrase: str, label: str = "", secret_names: tuple = (), kdf: Optional[dict] = None,
           check_passphrase: bool = True) -> dict:
    """Generate a new signing key (and random secrets) into a new key file."""
    if check_passphrase:
        problem = passphrase_problem(passphrase)
        if problem:
            raise KeyFileError(f"passphrase rejected: {problem}")
    secrets = {}
    for name in secret_names:
        if not SECRET_NAME.match(name):
            raise KeyFileError(f"secret names are lower-case identifiers: {name!r}")
        secrets[name] = bytearray(_secrets.token_bytes(SECRET_BYTES))
    seed = bytearray(_secrets.token_bytes(32))
    created = datetime.datetime.now(datetime.timezone.utc).replace(microsecond=0).isoformat()
    document = _document(seed, secrets, label, passphrase, kdf or new_kdf(), created)
    write_document(path, document)
    for buffer in [seed, *secrets.values()]:
        buffer[:] = bytes(len(buffer))
    return document


def load_document(path: Path) -> dict:
    try:
        document = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise KeyFileError(f"{path}: not a readable LaunchCore key file ({error.__class__.__name__})") from error
    if not isinstance(document, dict) or document.get("format") != FORMAT:
        raise KeyFileError(f"{path}: not a LaunchCore key file")
    if document.get("version") != VERSION:
        raise KeyFileError(f"{path}: unsupported key file version {document.get('version')!r}")
    for key in ("kdf", "cipher", "public", "ciphertext"):
        if key not in document:
            raise KeyFileError(f"{path}: missing {key!r}")
    if document["cipher"].get("name") != "chacha20-poly1305":
        raise KeyFileError(f"{path}: unsupported cipher")
    check_kdf_params(document["kdf"])
    return document


def decrypt(document: dict, passphrase: str) -> Keys:
    ed25519, ChaCha20Poly1305, serialization, InvalidTag = _crypto()
    key = derive_key(passphrase, document["kdf"])
    nonce = _b64decode(document["cipher"]["nonce"], "nonce")
    if len(nonce) != NONCE_BYTES:
        raise KeyFileError("malformed nonce")
    try:
        plaintext = ChaCha20Poly1305(key).decrypt(nonce, _b64decode(document["ciphertext"], "ciphertext"),
                                                  _aad(document))
    except InvalidTag:
        raise KeyFileError("wrong passphrase, or the key file was modified") from None
    data = json.loads(plaintext)
    seed = bytearray(bytes.fromhex(data["signing"]["ed25519_seed"]))
    secrets = {name: bytearray(bytes.fromhex(value)) for name, value in data.get("secrets", {}).items()}
    keys = Keys(seed, secrets, document.get("label", ""))
    # The authenticated public section must describe the decrypted key.
    public = document["public"]["signing"]
    if public.get("public_key") != keys.public_key.hex() or sorted(secrets) != document["public"].get("secrets"):
        keys.wipe()
        raise KeyFileError("key file public section does not match its contents")
    return keys


def open_keys(path: Path, source: PassphraseSource) -> Keys:
    document = load_document(path)
    return decrypt(document, source.read(f"Passphrase for {path.name}"))


def rekey(path: Path, old_passphrase: str, new_passphrase: str, kdf: Optional[dict] = None,
          check_passphrase: bool = True, add_secrets: Optional[dict] = None,
          remove_secrets: tuple = ()) -> dict:
    """Re-encrypt under a new passphrase (fresh salt and nonce); optionally
    add or remove secrets. The signing key is unchanged."""
    if check_passphrase:
        problem = passphrase_problem(new_passphrase)
        if problem:
            raise KeyFileError(f"passphrase rejected: {problem}")
    document = load_document(path)
    with decrypt(document, old_passphrase) as keys:
        secrets = {name: bytearray(value) for name, value in keys._secrets.items()}
        for name in remove_secrets:
            if name not in secrets:
                raise KeyFileError(f"no secret named {name!r}")
            del secrets[name]
        for name, value in (add_secrets or {}).items():
            if not SECRET_NAME.match(name):
                raise KeyFileError(f"secret names are lower-case identifiers: {name!r}")
            if name in secrets:
                raise KeyFileError(f"a secret named {name!r} already exists")
            if len(value) != SECRET_BYTES:
                raise KeyFileError(f"secrets are {SECRET_BYTES} bytes")
            secrets[name] = bytearray(value)
        new = _document(keys._seed, secrets, document.get("label", ""), new_passphrase,
                        kdf or dict(document["kdf"], salt=_b64encode(_secrets.token_bytes(SALT_BYTES))),
                        document.get("created", ""))
        for buffer in secrets.values():
            buffer[:] = bytes(len(buffer))
    write_document(path, new, overwrite=True)
    return new


def public_key_text(document: dict) -> str:
    signing = document["public"]["signing"]
    label = document.get("label") or "(no label)"
    return ("# LaunchCore Ed25519 signing public key (not secret; commit it).\n"
            f"# label: {label}\n"
            f"# key id: {signing['key_id']}  fingerprint: {signing['fingerprint']}\n"
            f"ed25519:{signing['public_key']}\n")


def parse_public_key_text(text: str) -> bytes:
    """Parse a .pub file (the format launchcore_add_signing_public_keys reads)."""
    found = None
    for line in text.splitlines():
        line = line.strip().lower()
        if not line or line.startswith("#"):
            continue
        line = line.removeprefix("ed25519:")
        if found is not None or not re.fullmatch(r"[0-9a-f]{64}", line):
            raise KeyFileError("a .pub file holds exactly one line 'ed25519:<64 hex digits>'")
        found = bytes.fromhex(line)
    if found is None:
        raise KeyFileError("no public key in the .pub file")
    return found
