"""Decision logic of tools/launchcore_venv.py with faked imports, uv and
subprocess calls (nothing is created or installed)."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import launchcore_venv as lv  # noqa: E402


def finder(present: set):
    return lambda name: object() if name in present else None


def fake_venv(tmp_path: Path, requirements: Path, stamped: bool = True) -> Path:
    venv = tmp_path / "venv"
    lv.venv_python(venv).parent.mkdir(parents=True)
    lv.venv_python(venv).write_text("")
    (venv / "pyvenv.cfg").write_text("home = /usr\n")
    if stamped:
        (venv / lv.STAMP_NAME).write_text(lv.requirements_digest(requirements) + "\n")
    return venv


@pytest.fixture
def requirements(tmp_path: Path) -> Path:
    path = tmp_path / "requirements.txt"
    path.write_text("cryptography==50.0.2\n")
    return path


def test_modules_present_runs_in_place(tmp_path: Path, requirements: Path) -> None:
    p = lv.plan(["cryptography"], env={"LAUNCHCORE_VENV": str(tmp_path / "v")}, which=lambda _: None,
                find_spec=finder({"cryptography"}), requirements=requirements, prefix="/usr")
    assert p.actions == ()


@pytest.mark.parametrize("uv", [None, "/usr/bin/uv"])
def test_no_venv_creates_installs_reexecs(tmp_path: Path, requirements: Path, uv) -> None:
    env = {"LAUNCHCORE_VENV": str(tmp_path / "v")}
    p = lv.plan(["cryptography"], env=env, which=lambda _: uv, find_spec=finder(set()),
                requirements=requirements, prefix="/usr")
    assert p.actions == ("create", "install", "reexec") and p.uv == uv
    calls, execs = [], []

    def run(cmd, check):
        calls.append(cmd)
        if cmd[1:2] == ["venv"] or cmd[1:3] == ["-m", "venv"]:
            lv.venv_python(Path(cmd[-1])).parent.mkdir(parents=True)
        return subprocess.CompletedProcess(cmd, 0)

    lv.execute(p, Path("/x/tool.py"), ["--flag"], run=run, execv=lambda *a: execs.append(a),
               requirements=requirements)
    if uv:
        assert calls[0][:2] == [uv, "venv"] and calls[1][:3] == [uv, "pip", "install"]
        assert "--python" in calls[1] and str(lv.venv_python(p.venv)) in calls[1]
    else:
        assert calls[0][1:3] == ["-m", "venv"]
        assert calls[1][0] == str(lv.venv_python(p.venv)) and calls[1][1:4] == ["-m", "pip", "install"]
    # Never the starting interpreter's pip, never a system install.
    assert not any(cmd[0] == sys.executable and "pip" in cmd for cmd in calls)
    assert (p.venv / lv.STAMP_NAME).read_text().strip() == lv.requirements_digest(requirements)
    program, argv, env_out = execs[0]
    assert program == str(lv.venv_python(p.venv)) and argv[1:] == ["/x/tool.py", "--flag"]
    assert env_out[lv.REEXEC_MARK] == "1"


def test_existing_venv_is_reused(tmp_path: Path, requirements: Path) -> None:
    venv = fake_venv(tmp_path, requirements)
    p = lv.plan(["cryptography"], env={"LAUNCHCORE_VENV": str(venv)}, which=lambda _: None,
                find_spec=finder(set()), requirements=requirements, prefix="/usr")
    assert p.actions == ("reexec",)


def test_changed_requirements_reinstall(tmp_path: Path, requirements: Path) -> None:
    venv = fake_venv(tmp_path, requirements)
    requirements.write_text("cryptography==50.0.2\npyserial==3.5\n")
    p = lv.plan(["serial"], env={"LAUNCHCORE_VENV": str(venv)}, which=lambda _: "/usr/bin/uv",
                find_spec=finder(set()), requirements=requirements, prefix="/usr")
    assert p.actions == ("install", "reexec")


def test_inside_venv_still_missing_is_an_error(tmp_path: Path, requirements: Path) -> None:
    venv = fake_venv(tmp_path, requirements)
    with pytest.raises(lv.BootstrapError, match="not installed"):
        lv.plan(["cryptography"], env={"LAUNCHCORE_VENV": str(venv)}, which=lambda _: None,
                find_spec=finder(set()), requirements=requirements, prefix=str(venv))
    with pytest.raises(lv.BootstrapError):
        lv.plan(["cryptography"], env={"LAUNCHCORE_VENV": str(venv), lv.REEXEC_MARK: "1"},
                which=lambda _: None, find_spec=finder(set()), requirements=requirements, prefix="/usr")


def test_opt_out(tmp_path: Path, requirements: Path) -> None:
    with pytest.raises(lv.BootstrapError, match="LAUNCHCORE_NO_VENV"):
        lv.plan(["cryptography"], env={"LAUNCHCORE_NO_VENV": "1"}, which=lambda _: None,
                find_spec=finder(set()), requirements=requirements, prefix="/usr")


def test_offline_install_failure_is_clear(tmp_path: Path, requirements: Path) -> None:
    p = lv.plan(["cryptography"], env={"LAUNCHCORE_VENV": str(tmp_path / "v")}, which=lambda _: None,
                find_spec=finder(set()), requirements=requirements, prefix="/usr")

    def run(cmd, check):
        if "install" in cmd:
            raise subprocess.CalledProcessError(1, cmd)
        lv.venv_python(Path(cmd[-1])).parent.mkdir(parents=True)
        return subprocess.CompletedProcess(cmd, 0)

    with pytest.raises(lv.BootstrapError, match="not writable.*network"):
        lv.execute(p, Path("/x/tool.py"), [], run=run, execv=lambda *a: None, requirements=requirements)
    assert not (p.venv / lv.STAMP_NAME).exists()


def test_never_removes_a_directory_that_is_not_a_venv(tmp_path: Path, requirements: Path) -> None:
    target = tmp_path / "v"
    target.mkdir()
    (target / "precious.txt").write_text("keep")
    p = lv.plan(["cryptography"], env={"LAUNCHCORE_VENV": str(target)}, which=lambda _: None,
                find_spec=finder(set()), requirements=requirements, prefix="/usr")
    assert "create" in p.actions
    with pytest.raises(lv.BootstrapError, match="not a Python virtual environment"):
        lv.execute(p, Path("/x/tool.py"), [], run=lambda cmd, check: None, execv=lambda *a: None,
                   requirements=requirements)
    assert (target / "precious.txt").read_text() == "keep"


def test_default_location_is_gitignored() -> None:
    assert lv.venv_dir({}) == ROOT / ".venv"
    assert ".venv/" in (ROOT / ".gitignore").read_text().split()
    pins = [line for line in (ROOT / "tools" / "requirements.txt").read_text().splitlines()
            if line and not line.startswith("#")]
    assert pins and all("==" in line for line in pins)


def test_unwritable_uv_cache_retries_without_cache(tmp_path: Path, requirements: Path) -> None:
    venv = fake_venv(tmp_path, requirements, stamped=False)
    p = lv.Plan(("install", "reexec"), "/bin/uv", venv)
    calls = []

    def run(cmd, check):
        calls.append(cmd)
        if cmd[:3] == ["/bin/uv", "pip", "install"] and "--no-cache" not in cmd:
            raise subprocess.CalledProcessError(2, cmd)  # "Failed to write to the client cache"
        return subprocess.CompletedProcess(cmd, 0)

    execs = []
    lv.execute(p, Path("/x/tool.py"), [], run=run, execv=lambda *a: execs.append(a), requirements=requirements)
    assert "--no-cache" in calls[1]
    assert len(calls) == 2
    assert (venv / lv.STAMP_NAME).exists() and execs


def test_uv_failing_twice_falls_back_to_the_venv_pip(tmp_path: Path, requirements: Path) -> None:
    venv = fake_venv(tmp_path, requirements, stamped=False)
    p = lv.Plan(("install", "reexec"), "/bin/uv", venv)
    calls = []

    def run(cmd, check):
        calls.append(cmd)
        if cmd[0] == "/bin/uv":
            raise subprocess.CalledProcessError(2, cmd)
        return subprocess.CompletedProcess(cmd, 0)

    lv.execute(p, Path("/x/tool.py"), [], run=run, execv=lambda *a: None, requirements=requirements)
    py = str(lv.venv_python(venv))
    assert calls[2] == [py, "-m", "ensurepip", "--upgrade"]
    assert calls[3][:4] == [py, "-m", "pip", "install"]
    assert (venv / lv.STAMP_NAME).exists()


def test_all_install_attempts_failing_is_one_clear_error(tmp_path: Path, requirements: Path) -> None:
    venv = fake_venv(tmp_path, requirements, stamped=False)
    p = lv.Plan(("install", "reexec"), "/bin/uv", venv)

    def run(cmd, check):
        raise subprocess.CalledProcessError(2, cmd)

    with pytest.raises(lv.BootstrapError, match="uv cache clean"):
        lv.execute(p, Path("/x/tool.py"), [], run=run, execv=lambda *a: None, requirements=requirements)
    assert not (venv / lv.STAMP_NAME).exists()


def test_uv_venv_failure_falls_back_to_stdlib_venv(tmp_path: Path, requirements: Path) -> None:
    venv = tmp_path / "venv"
    p = lv.Plan(("create", "install", "reexec"), "/bin/uv", venv)
    calls = []

    def run(cmd, check):
        calls.append(cmd)
        if cmd[0] == "/bin/uv":
            raise subprocess.CalledProcessError(2, cmd)
        if cmd[1:3] == ["-m", "venv"]:
            lv.venv_python(venv).parent.mkdir(parents=True)
            (venv / "pyvenv.cfg").write_text("home = /usr\n")
        return subprocess.CompletedProcess(cmd, 0)

    lv.execute(p, Path("/x/tool.py"), [], run=run, execv=lambda *a: None, requirements=requirements)
    assert calls[1] == [sys.executable, "-m", "venv", str(venv)]
    py = str(lv.venv_python(venv))
    assert [py, "-m", "ensurepip", "--upgrade"] in calls
    assert (venv / lv.STAMP_NAME).exists()
