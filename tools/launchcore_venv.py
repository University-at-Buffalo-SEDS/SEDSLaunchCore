"""Virtual environment bootstrap for LaunchCore's host tools (stdlib only).

The key, signing and flash tools need third-party packages (`cryptography`,
`argon2-cffi`, `pyserial`, and `keyring` when they may use the OS password
store; pinned in tools/requirements.txt). Each tool calls ensure() first:

  * when the packages it needs already import (for example a board's own
    build venv installed them), nothing happens;
  * otherwise the LaunchCore venv is created on first use -- `uv venv` when
    uv is on PATH, else `python3 -m venv` -- the pinned requirements are
    installed into it (`uv pip install` or the venv's pip), a stamp records
    the requirements hash so later runs skip the install, and the tool
    re-executes itself with the venv's interpreter.

Packages are only ever installed into that venv, never into the interpreter
that started the tool. The venv lives in <LaunchCore>/.venv (git-ignored), or
wherever LAUNCHCORE_VENV points. LAUNCHCORE_NO_VENV=1 disables the bootstrap
(the tool then reports the missing packages). A failed uv install (often an
unwritable uv cache, e.g. ~/.cache/uv once created with sudo) is retried with
`uv pip install --no-cache`, then with the venv's own pip. When every attempt
fails the error names the likely causes and the command to run by hand.
"""

from __future__ import annotations

import hashlib
import importlib.util
import os
import shutil
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Optional, Sequence

ROOT = Path(__file__).resolve().parents[1]
REQUIREMENTS = ROOT / "tools" / "requirements.txt"
STAMP_NAME = ".launchcore-requirements.sha256"
REEXEC_MARK = "LAUNCHCORE_IN_VENV"


class BootstrapError(RuntimeError):
    """The environment could not be prepared; the message says what to do."""


def venv_dir(env: Optional[dict] = None) -> Path:
    env = os.environ if env is None else env
    return Path(env["LAUNCHCORE_VENV"]).expanduser() if env.get("LAUNCHCORE_VENV") else ROOT / ".venv"


def venv_python(venv: Path) -> Path:
    return venv / ("Scripts/python.exe" if os.name == "nt" else "bin/python")


def requirements_digest(requirements: Path = REQUIREMENTS) -> str:
    h = hashlib.sha256(requirements.read_bytes() if requirements.exists() else b"")
    h.update(f"{sys.version_info.major}.{sys.version_info.minor}".encode())
    return h.hexdigest()


def missing_modules(modules: Sequence[str], find_spec: Callable = importlib.util.find_spec) -> list[str]:
    missing = []
    for name in modules:
        try:
            if find_spec(name) is None:
                missing.append(name)
        except (ImportError, ValueError):
            missing.append(name)
    return missing


@dataclass(frozen=True)
class Plan:
    """What ensure() will do. actions: subset of create, install, reexec;
    empty means run in the current interpreter."""
    actions: tuple
    uv: Optional[str]
    venv: Path


def plan(modules: Sequence[str], *, env: Optional[dict] = None, which: Callable = shutil.which,
         find_spec: Callable = importlib.util.find_spec, requirements: Path = REQUIREMENTS,
         prefix: Optional[str] = None) -> Plan:
    """Decide how to get `modules` importable. Pure apart from reading the
    venv's stamp file, so it can be tested with fakes."""
    env = os.environ if env is None else env
    venv = venv_dir(env)
    uv = which("uv")
    missing = missing_modules(modules, find_spec)
    if not missing:
        return Plan((), uv, venv)
    if env.get("LAUNCHCORE_NO_VENV"):
        raise BootstrapError(_missing_message(missing, venv, "LAUNCHCORE_NO_VENV is set"))
    prefix = sys.prefix if prefix is None else prefix
    inside = _same_path(Path(prefix), venv)
    if inside or env.get(REEXEC_MARK):
        # Already re-executed into the venv and still missing something: the
        # install did not take; do not loop.
        raise BootstrapError(_missing_message(missing, venv, f"they are not installed in {venv}"))
    actions = []
    if not venv_python(venv).exists():
        actions.append("create")
    stamp = venv / STAMP_NAME
    if "create" in actions or not stamp.exists() or stamp.read_text().strip() != requirements_digest(requirements):
        actions.append("install")
    actions.append("reexec")
    return Plan(tuple(actions), uv, venv)


def _same_path(a: Path, b: Path) -> bool:
    try:
        return a.resolve() == b.resolve()
    except OSError:
        return False


def _missing_message(missing: Sequence[str], venv: Path, why: str) -> str:
    return (f"missing Python package(s): {', '.join(missing)} ({why}).\n"
            f"Install them into a virtual environment, for example:\n"
            f"  python3 -m venv {venv} && {venv_python(venv)} -m pip install -r {REQUIREMENTS}\n"
            "and run the tool with that interpreter. LaunchCore never installs into the system Python.")


def _log(message: str) -> None:
    print(f"[launchcore venv] {message}", file=sys.stderr, flush=True)


def create_commands(venv: Path, uv: Optional[str]) -> list[list[str]]:
    if uv:
        return [[uv, "venv", "--quiet", "--python", sys.executable, str(venv)]]
    return [[sys.executable, "-m", "venv", str(venv)]]


def install_commands(venv: Path, uv: Optional[str], requirements: Path = REQUIREMENTS) -> list[list[str]]:
    py = str(venv_python(venv))
    if uv:
        return [[uv, "pip", "install", "--quiet", "--python", py, "-r", str(requirements)]]
    return [[py, "-m", "pip", "install", "--quiet", "--disable-pip-version-check", "-r", str(requirements)]]


def fallback_install_commands(venv: Path, uv: Optional[str], requirements: Path = REQUIREMENTS) -> list[list[list[str]]]:
    """Attempts after the first install command fails, in order. uv's shared
    cache can be unwritable (a cache directory once created by `sudo uv`, a
    full or read-only home): retry uv without the cache, then use the venv's
    own pip (a uv-made venv has no pip until ensurepip adds it)."""
    if not uv:
        return []
    py = str(venv_python(venv))
    return [
        [[uv, "pip", "install", "--quiet", "--no-cache", "--python", py, "-r", str(requirements)]],
        [[py, "-m", "ensurepip", "--upgrade"],
         [py, "-m", "pip", "install", "--quiet", "--disable-pip-version-check", "-r", str(requirements)]],
    ]


def _install(venv: Path, uv: Optional[str], requirements: Path, run: Callable) -> None:
    attempts = [install_commands(venv, uv, requirements), *fallback_install_commands(venv, uv, requirements)]
    for index, commands in enumerate(attempts):
        try:
            for cmd in commands:
                run(cmd, check=True)
            return
        except (OSError, subprocess.CalledProcessError) as error:
            if index == len(attempts) - 1:
                raise
            nxt = "uv without its cache" if index == 0 else "the venv's pip"
            _log(f"install failed ({error}); retrying with {nxt}. If uv's cache is not writable, "
                 "fix its ownership (for example `sudo chown -R \"$USER\" ~/.cache/uv`) or run `uv cache clean`.")


def execute(p: Plan, script: Path, argv: Sequence[str], *, run: Callable = subprocess.run,
            execv: Callable = os.execve, requirements: Path = REQUIREMENTS) -> None:
    """Carry out a plan; returns only when the plan is empty (or execv is a fake)."""
    if not p.actions:
        return
    venv = p.venv
    try:
        if "create" in p.actions:
            if venv.exists() or venv.is_symlink():
                # Half-created or from another platform: start over, but only
                # ever remove a directory that is a virtual environment.
                if venv.is_symlink() or not (venv / "pyvenv.cfg").is_file():
                    raise BootstrapError(f"{venv} exists but is not a Python virtual environment; "
                                         "move it away or set LAUNCHCORE_VENV")
                shutil.rmtree(venv)
            _log(f"creating {venv} with {'uv' if p.uv else sys.executable + ' -m venv'}")
            try:
                for cmd in create_commands(venv, p.uv):
                    run(cmd, check=True)
            except (OSError, subprocess.CalledProcessError) as error:
                if not p.uv:
                    raise
                # uv could not make it (for example its cache is not writable):
                # the standard library can. Clear only a venv uv left behind.
                _log(f"uv venv failed ({error}); creating it with {sys.executable} -m venv")
                if venv.is_dir() and not venv.is_symlink() and ((venv / "pyvenv.cfg").is_file() or not any(venv.iterdir())):
                    shutil.rmtree(venv)
                for cmd in create_commands(venv, None):
                    run(cmd, check=True)
        if "install" in p.actions:
            _log(f"installing {requirements.name} with {'uv' if p.uv else 'pip'}")
            _install(venv, p.uv, requirements, run)
            (venv / STAMP_NAME).write_text(requirements_digest(requirements) + "\n")
    except (OSError, subprocess.CalledProcessError) as error:
        raise BootstrapError(
            f"could not prepare {venv}: {error}.\nThe output above says why. Common causes: uv's cache "
            "is not writable (`sudo chown -R \"$USER\" ~/.cache/uv`, or `uv cache clean`), no network "
            "access, or a package index that cannot be reached. To install by hand (offline: from a "
            f"local wheelhouse with --no-index --find-links DIR):\n"
            f"  {venv_python(venv)} -m pip install -r {requirements}") from error
    py = venv_python(venv)
    env = dict(os.environ, **{REEXEC_MARK: "1"})
    execv(str(py), [str(py), str(script), *argv], env)


def ensure(modules: Sequence[str], script: str, argv: Optional[Sequence[str]] = None) -> None:
    """Make `modules` importable, re-executing `script` inside the LaunchCore
    venv when needed. Raises BootstrapError with instructions on failure."""
    argv = list(sys.argv[1:] if argv is None else argv)
    execute(plan(modules), Path(script).resolve(), argv)
