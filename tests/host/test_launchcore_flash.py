"""tools/launchcore_flash.py: dry runs, programmer commands with a mocked
runner, the LCRP stages against the C bootloader core over pipes, signing
checks, and the protection stage's confirmations. Nothing touches hardware."""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import launchcore_flash as lf  # noqa: E402
import launchcore_recover as lcrp  # noqa: E402
import launchcore_signing as signing  # noqa: E402
import lcrp_crosscheck as cross  # noqa: E402


def write_profile(tmp_path: Path, **overrides) -> Path:
    data = {
        "name": "bench-board",
        "device_id": "0x483",
        "programmer": {"tool": "stm32cubeprogrammer", "connect": "port=SWD mode=UR"},
        "bootloader": {"file": "bl.bin", "address": "0x08000000", "max_size": "0x20000"},
        "erase_sectors": [1, 2],
        "persist_sectors": [3, 4],
        "slot_a_base": "0x0",
        "app": "app.img",
        "recovery": {"port": "/dev/null-test", "wait": 5},
        "protect": {"wrp": ["nWRP0=0"], "rdp1": ["RDP=0xBB"], "rdp2": ["RDP=0xCC"], "allow_rdp2": False},
    }
    data.update(overrides)
    (tmp_path / "bl.bin").write_bytes(b"\x01" * 4096)
    (tmp_path / "app.img").write_bytes(signing.mark_nosign(cross.make_image(0x0, 3000)))
    path = tmp_path / "board.flash.json"
    path.write_text(json.dumps(data))
    return path


class Recorder:
    def __init__(self, device_id: str = "0x483"):
        self.calls = []
        self.device_id = device_id

    def __call__(self, cmd, capture_output=False, text=True, timeout=None):
        self.calls.append(cmd)
        out = f"ST-LINK SN : 123\nDevice ID : {self.device_id}\n" if "-w" not in cmd and "-ob" not in cmd else ""
        return subprocess.CompletedProcess(cmd, 0, stdout=out, stderr="")


def no_runner(*args, **kwargs):
    raise AssertionError("dry run executed a command")


def test_profile_paths_are_relative_to_the_profile(tmp_path: Path) -> None:
    profile = lf.Profile.load(write_profile(tmp_path))
    assert profile.bootloader_file == tmp_path / "bl.bin" and profile.app == tmp_path / "app.img"
    assert profile.device_id == 0x483 and profile.slot_a_base == 0 and profile.erase_sectors == [1, 2]
    for example in (ROOT / "examples" / "flash_profiles").glob("*.json"):
        assert lf.Profile.load(example).name


def test_dry_run_prints_every_step_and_runs_nothing(tmp_path: Path) -> None:
    logs = []
    options = lf.Options(stages=lf.parse_stages("all", "rdp1"), dry_run=True, protect="rdp1",
                         programmer="STM32_Programmer_CLI", provision_entries=["device-name=str:x"])
    lf.Flasher(lf.Profile.load(write_profile(tmp_path)), options, runner=no_runner,
               open_transport=lambda: pytest.fail("dry run opened the port"),
               log=lambda k, m: logs.append((k, m)), sleep=lambda s: None).run()
    text = "\n".join(m for _, m in logs)
    assert f"STM32_Programmer_CLI -c port=SWD mode=UR -e 1 2 -w {tmp_path / 'bl.bin'} 0x08000000 -v -rst" in text
    assert "LCRP: CAPS check, BEGIN" in text and "PROV_COMMIT" in text and "RESET" in text
    assert "-ob nWRP0=0" in text and "-ob RDP=0xBB" in text and "RDP=0xCC" not in text
    assert "dry run: nothing written" in text


def test_bootloader_stage_checks_device_and_programs(tmp_path: Path) -> None:
    runner = Recorder()
    options = lf.Options(stages=("bootloader",), programmer="CLI", erase_persist=True)
    lf.Flasher(lf.Profile.load(write_profile(tmp_path)), options, runner=runner, log=lambda k, m: None).run()
    assert runner.calls[0] == ["CLI", "-c", "port=SWD", "mode=UR"]
    assert runner.calls[1] == ["CLI", "-c", "port=SWD", "mode=UR", "-e", "1", "2", "3", "4", "-w",
                               str(tmp_path / "bl.bin"), "0x08000000", "-v", "-rst"]
    wrong = Recorder("0x469")
    with pytest.raises(lf.FlashError, match="expected device id 0x483"):
        lf.Flasher(lf.Profile.load(write_profile(tmp_path)), options, runner=wrong, log=lambda k, m: None).run()
    assert len(wrong.calls) == 1  # nothing programmed


def test_bootloader_too_large_is_refused(tmp_path: Path) -> None:
    path = write_profile(tmp_path)
    (tmp_path / "bl.bin").write_bytes(bytes(0x20001))
    with pytest.raises(lf.FlashError, match="bootloader region holds"):
        lf.Flasher(lf.Profile.load(path), lf.Options(stages=("bootloader",)), runner=no_runner,
                   log=lambda k, m: None).run()


def test_openocd_commands(tmp_path: Path) -> None:
    profile = lf.Profile.load(write_profile(tmp_path, programmer={
        "tool": "openocd", "configs": ["interface/stlink.cfg", "target/stm32g4x.cfg"]}))
    programmer = lf.Programmer(profile, "openocd", True, no_runner, lambda k, m: None)
    cmd = programmer.program_command(tmp_path / "bl.bin", [1, 2])
    assert cmd[:5] == ["openocd", "-f", "interface/stlink.cfg", "-f", "target/stm32g4x.cfg"]
    assert "flash erase_sector 0 1 1; flash erase_sector 0 2 2" in cmd[-1] and "verify" in cmd[-1]
    with pytest.raises(lf.FlashError, match="option bytes"):
        programmer.option_bytes_command(["RDP=0xBB"])


def caps(mode: int, keys: tuple = ()) -> lcrp.Caps:
    return lcrp.Caps(2, 7, 1, 0, 16, mode, keys, 1024, bytes(16))


def test_signing_checks_before_upload(tmp_path: Path) -> None:
    f = lf.Flasher(lf.Profile.load(write_profile(tmp_path)), lf.Options(stages=("app",)), log=lambda k, m: None)
    image = cross.make_image(0x0, 500)
    unsigned = signing.parse_image(image)
    nosign = signing.parse_image(signing.mark_nosign(image))

    class Signer:
        key_id = 0x1234ABCD

        def sign(self, message):
            return bytes(64)

    signed = signing.parse_image(signing.sign_image(image, Signer()))
    with pytest.raises(lf.FlashError, match="requires signed images"):
        f.check_signing(unsigned, caps(1, (0x1234ABCD,)))
    with pytest.raises(lf.FlashError, match="requires signed images"):
        f.check_signing(nosign, caps(1, (0x1234ABCD,)))
    with pytest.raises(lf.FlashError, match="does not trust"):
        f.check_signing(signed, caps(1, (0x99999999,)))
    f.check_signing(signed, caps(1, (0x1234ABCD,)))
    with pytest.raises(lf.FlashError, match="NO-SIGN bench bootloader"):
        f.check_signing(signed, caps(0))
    f.check_signing(nosign, caps(0))
    f.check_signing(unsigned, caps(0))


@pytest.fixture(scope="module")
def device():
    out_dir = cross.ROOT / "build" / "pytest-lcrp"
    out_dir.mkdir(parents=True, exist_ok=True)
    built = cross.build_device(out_dir)
    if built is None:
        pytest.skip("no host C compiler / POSIX pipes")
    return built


def test_lcrp_stages_against_the_c_bootloader(tmp_path: Path, device) -> None:
    """app (FINISH_STAY), provision (sequence from the board), verify, RESET."""
    logs = []
    with cross.PipeDevice(device) as port:
        options = lf.Options(stages=lf.parse_stages("lcrp", "none"), manual_reset=True, wait=5,
                             provision_entries=["device-name=str:bench-01", "0x8001=hex:00112233"])
        f = lf.Flasher(lf.Profile.load(write_profile(tmp_path)), options, runner=no_runner,
                       open_transport=lambda: _NoClose(port), log=lambda k, m: logs.append((k, m)))
        f.run()
        code, err = port.finish()
    assert code == 0 and "pending_slot=0" in err, (code, err)
    text = "\n".join(m for _, m in logs)
    assert "signing no-sign" in text and "NO-SIGN bench bootloader" in text
    assert "sequence 1" in text and "provisioning record verified" in text and "board reset" in text


def test_signed_image_refused_by_no_sign_board_before_upload(tmp_path: Path, device) -> None:
    profile = write_profile(tmp_path)

    class Signer:
        key_id = 0x1234ABCD

        def sign(self, message):
            return bytes(64)

    (tmp_path / "app.img").write_bytes(signing.sign_image(cross.make_image(0x0, 3000), Signer()))
    with cross.PipeDevice(device) as port:
        f = lf.Flasher(lf.Profile.load(profile), lf.Options(stages=("app",), manual_reset=True, wait=5),
                       runner=no_runner, open_transport=lambda: _NoClose(port), log=lambda k, m: None)
        with pytest.raises(lf.FlashError, match="NO-SIGN bench bootloader"):
            f.run()
        assert lcrp.require_ok(lcrp.transact(port, lcrp.OP_INFO), "INFO").expected_offset == 0  # nothing sent


class _NoClose:
    def __init__(self, port):
        self.port = port

    def __enter__(self):
        return self.port

    def __exit__(self, *exc):
        return False


def protect_flasher(tmp_path: Path, level: str, answers: list, allow_rdp2: bool = False):
    path = write_profile(tmp_path, protect={"wrp": ["nWRP0=0"], "rdp1": ["RDP=0xBB"], "rdp2": ["RDP=0xCC"],
                                            "allow_rdp2": allow_rdp2})
    runner = Recorder()
    prompts = []
    feed = iter(answers)
    f = lf.Flasher(lf.Profile.load(path), lf.Options(stages=("protect",), protect=level, apply_protection=True,
                                                     programmer="CLI"),
                   runner=runner, confirm=lambda p: prompts.append(p) or next(feed), log=lambda k, m: None)
    return f, runner, prompts


def written(runner: Recorder) -> list:
    return [c[c.index("-ob") + 1:] for c in runner.calls if "-ob" in c and "displ" not in c]


def test_protection_needs_typed_yes(tmp_path: Path) -> None:
    f, runner, _ = protect_flasher(tmp_path, "rdp1", ["yes", "YES"])
    with pytest.raises(lf.FlashError, match="not confirmed; nothing written"):
        f.run()
    assert written(runner) == []
    f, runner, _ = protect_flasher(tmp_path, "rdp1", ["yes", "yes"])
    f.run()
    assert written(runner) == [["nWRP0=0"], ["RDP=0xBB"]]


def test_rdp2_is_opt_in_per_board_and_needs_the_phrase(tmp_path: Path) -> None:
    f, runner, _ = protect_flasher(tmp_path, "rdp2", ["yes", "yes", "PERMANENTLY LOCK bench-board"])
    with pytest.raises(lf.FlashError, match="IRREVERSIBLE"):
        f.run()
    assert runner.calls == []
    for wrong in ("yes", "permanently lock bench-board", "PERMANENTLY LOCK other-board"):
        f, runner, _ = protect_flasher(tmp_path, "rdp2", ["yes", "yes", wrong], allow_rdp2=True)
        with pytest.raises(lf.FlashError, match="RDP level 2 not confirmed"):
            f.run()
        assert written(runner) == []  # not even WRP / RDP 1
    f, runner, prompts = protect_flasher(tmp_path, "rdp2", ["yes", "yes", "PERMANENTLY LOCK bench-board"],
                                         allow_rdp2=True)
    f.run()
    assert written(runner) == [["nWRP0=0"], ["RDP=0xBB"], ["RDP=0xCC"]]
    assert "can never be undone" in prompts[-1]


def test_protection_dry_run_by_default(tmp_path: Path) -> None:
    path = write_profile(tmp_path)
    runner = Recorder()
    logs = []
    lf.Flasher(lf.Profile.load(path), lf.Options(stages=("protect",), protect="rdp1"), runner=runner,
               confirm=lambda p: pytest.fail("asked without --apply-protection"),
               log=lambda k, m: logs.append(m)).run()
    assert runner.calls == [] and any("dry run: nothing written" in m for m in logs)


def test_cli_dry_run(tmp_path: Path) -> None:
    path = write_profile(tmp_path)
    result = subprocess.run([sys.executable, str(ROOT / "tools" / "launchcore_flash.py"), "--profile", str(path),
                             "--dry-run", "--programmer-cli", "STM32_Programmer_CLI"],
                            capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    assert "-w" in result.stdout and "PROV_COMMIT" in result.stdout
    bad = subprocess.run([sys.executable, str(ROOT / "tools" / "launchcore_flash.py"), "--profile", str(path),
                          "--dry-run", "--stage", "bootloader,flight"], capture_output=True, text=True)
    assert bad.returncode == 1 and "unknown stage" in bad.stderr
