#!/usr/bin/env python3
"""Factory-flash a LaunchCore board through its bootloader.

Generic version of the H7-Prototype `./build.py flash` flow, for boards whose
slots live in internal flash or in external QSPI/OCTOSPI/HyperFlash that the
programmer cannot write directly:

  1. bootloader   SWD: check the device id, erase the metadata (so the new
                  bootloader starts in recovery), program + verify the
                  bootloader, reset          (STM32_Programmer_CLI or OpenOCD)
  2. app          LCRP over the recovery UART/USB: CAPS, then the slot-A image
                  (signature policy checked against the bootloader first)
  3. provision    LCRP: a provisioning blob (device secrets such as the E2E
                  key, device name, config), signed with the key file and
                  bound to the MCU UID, stored in internal flash
  4. verify       LCRP: the board's provisioning digest matches; RESET into
                  the application
  5. protect      only with --protect: WRP / RDP level 1 / RDP level 2 option
                  bytes, printed as a plan unless --apply-protection and a
                  typed confirmation (RDP 2 also needs allow_rdp2 in the
                  profile and the phrase "PERMANENTLY LOCK <board>")

Boards describe themselves in a JSON profile (docs/flashing.md):

    launchcore_flash.py --profile board.flash.json --app build/app.slotA.img \\
        --key-file keys/seds-signing.lckey --provision-entry device-name=str:h7-001 \\
        --provision-entry e2e-key=secret:e2e

--dry-run prints every programmer command and LCRP step without touching
hardware. Stages can be run alone with --stage. The key file's passphrase
comes from --passphrase-fd/--passphrase-file or LAUNCHCORE_KEY_PASSPHRASE*,
else from the OS password store after `launchcore_keys.py remember` (not with
--no-keyring), else from the terminal.
"""

from __future__ import annotations

import argparse
import json
import re
import shlex
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Optional

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))

import launchcore_recover as lcrp  # noqa: E402
import launchcore_signing as signing  # noqa: E402

STAGES = ("bootloader", "app", "provision", "verify", "protect")
PROTECT_LEVELS = ("none", "wrp", "rdp1", "rdp2")
CLI_NAMES = ("STM32_Programmer_CLI", "STM32ProgrammerCLI")


class FlashError(RuntimeError):
    """Shown to the user verbatim; never contains key material."""


def _int(value) -> int:
    return value if isinstance(value, int) else int(str(value), 0)


# ---------------------------------------------------------------------------
# Board profile
# ---------------------------------------------------------------------------

@dataclass
class Profile:
    name: str
    root: Path
    device_id: Optional[int]
    programmer: dict
    bootloader_file: Optional[Path]
    bootloader_address: int
    bootloader_max_size: Optional[int]
    erase_sectors: list
    persist_sectors: list
    slot_a_base: Optional[int]
    app: Optional[Path]
    recovery: dict
    public_keys: list
    protect: dict
    provision: dict = field(default_factory=dict)

    @classmethod
    def load(cls, path: Path) -> "Profile":
        try:
            data = json.loads(path.read_text())
        except (OSError, ValueError) as error:
            raise FlashError(f"{path}: cannot read the board profile ({error})") from error
        root = path.resolve().parent

        def rel(value):
            return None if value in (None, "") else (root / value)

        boot = data.get("bootloader", {})
        if not re.fullmatch(r"[A-Za-z0-9_.-]+", str(data.get("name", ""))):
            raise FlashError(f"{path}: 'name' is required (letters, digits, . _ -)")
        return cls(
            name=data["name"], root=root,
            device_id=_int(data["device_id"]) if data.get("device_id") is not None else None,
            programmer=data.get("programmer", {"tool": "stm32cubeprogrammer", "connect": "port=SWD mode=UR"}),
            bootloader_file=rel(boot.get("file")),
            bootloader_address=_int(boot.get("address", 0x08000000)),
            bootloader_max_size=_int(boot["max_size"]) if boot.get("max_size") is not None else None,
            erase_sectors=[_int(s) for s in data.get("erase_sectors", [])],
            persist_sectors=[_int(s) for s in data.get("persist_sectors", [])],
            slot_a_base=_int(data["slot_a_base"]) if data.get("slot_a_base") is not None else None,
            app=rel(data.get("app")),
            recovery=data.get("recovery", {}),
            public_keys=[root / p for p in data.get("signing", {}).get("public_keys", [])],
            protect=data.get("protect", {}),
            provision=data.get("provision", {}),
        )


# ---------------------------------------------------------------------------
# Programmers (stage 1 and 5)
# ---------------------------------------------------------------------------

class Programmer:
    """Builds programmer command lines; run() executes them unless dry-run."""

    def __init__(self, profile: Profile, executable: Optional[str], dry_run: bool, runner: Callable, log: Callable):
        self.profile = profile
        self.tool = profile.programmer.get("tool", "stm32cubeprogrammer")
        self.dry_run = dry_run
        self.runner = runner
        self.log = log
        if self.tool not in ("stm32cubeprogrammer", "openocd"):
            raise FlashError(f"unsupported programmer {self.tool!r} (stm32cubeprogrammer or openocd)")
        default = CLI_NAMES[0] if self.tool == "stm32cubeprogrammer" else "openocd"
        self.executable = executable or profile.programmer.get("executable") or \
            next((found for found in (shutil.which(n) for n in (CLI_NAMES if self.tool == "stm32cubeprogrammer"
                                                                else ("openocd",))) if found), None) or default

    def _connect(self) -> list[str]:
        return ["-c", *shlex.split(self.profile.programmer.get("connect", "port=SWD mode=UR"))]

    def _openocd(self, commands: str) -> list[str]:
        files = []
        for cfg in self.profile.programmer.get("configs", ["interface/stlink.cfg"]):
            files += ["-f", cfg]
        return [self.executable, *files, "-c", commands]

    def probe_command(self) -> list[str]:
        return [self.executable, *self._connect()] if self.tool == "stm32cubeprogrammer" else []

    def program_command(self, binary: Path, sectors: list) -> list[str]:
        # A .hex (tools/mkbootfactory.py) carries its own addresses.
        where = [] if binary.suffix.lower() == ".hex" else [f"0x{self.profile.bootloader_address:08X}"]
        if self.tool == "stm32cubeprogrammer":
            cmd = [self.executable, *self._connect()]
            if sectors:
                cmd += ["-e", *[str(s) for s in sorted(set(sectors))]]
            return cmd + ["-w", str(binary), *where, "-v", "-rst"]
        erase = "; ".join(f"flash erase_sector 0 {s} {s}" for s in sorted(set(sectors)))
        return self._openocd(f"init; reset halt; {erase + '; ' if erase else ''}"
                             f"program {' '.join([str(binary), *where])} verify; reset run; shutdown")

    def reset_command(self) -> list[str]:
        if self.tool == "stm32cubeprogrammer":
            return [self.executable, *self._connect(), "-rst"]
        return self._openocd("init; reset run; shutdown")

    def option_bytes_command(self, assignments: list) -> list[str]:
        if self.tool != "stm32cubeprogrammer":
            raise FlashError("option bytes are only supported with STM32_Programmer_CLI")
        return [self.executable, *self._connect(), "-ob", *assignments]

    def show_option_bytes_command(self) -> list[str]:
        if self.tool != "stm32cubeprogrammer":
            raise FlashError("option bytes are only supported with STM32_Programmer_CLI")
        return [self.executable, *self._connect(), "-ob", "displ"]

    def run(self, cmd: list[str], what: str, capture: bool = False) -> str:
        self.log("run", " ".join(shlex.quote(c) for c in cmd))
        if self.dry_run:
            return ""
        try:
            result = self.runner(cmd, capture_output=capture, text=True, timeout=300)
        except (OSError, subprocess.SubprocessError) as error:
            raise FlashError(f"{what}: could not run {cmd[0]}: {error}") from error
        if result.returncode != 0:
            tail = "\n".join(((result.stdout or "") + (result.stderr or "")).strip().splitlines()[-6:])
            raise FlashError(f"{what} failed (exit {result.returncode})\n{tail}")
        return (result.stdout or "") + (result.stderr or "")

    def check_device(self) -> None:
        if self.profile.device_id is None:
            return
        if self.tool != "stm32cubeprogrammer":
            self.log("warn", "device id check skipped (OpenOCD); make sure the right board is connected")
            return
        output = self.run(self.probe_command(), "connecting over SWD", capture=True)
        if self.dry_run:
            return
        found = re.search(r"Device ID\s*:\s*(0x[0-9a-fA-F]+)", re.sub(r"\x1b\[[0-9;]*m", "", output))
        device = int(found.group(1), 16) if found else None
        if device != self.profile.device_id:
            raise FlashError(f"refusing to flash: expected device id 0x{self.profile.device_id:03X}, found "
                             f"{'nothing' if device is None else f'0x{device:03X}'}; check the probe and wiring")


# ---------------------------------------------------------------------------
# Session
# ---------------------------------------------------------------------------

@dataclass
class Options:
    stages: tuple
    dry_run: bool = False
    app: Optional[Path] = None
    bootloader: Optional[Path] = None
    port: Optional[str] = None
    baud: int = 115200
    wait: float = 30.0
    manual_reset: bool = False
    erase_persist: bool = False
    key_file: Optional[Path] = None
    passphrase_fd: Optional[int] = None
    passphrase_file: Optional[Path] = None
    no_keyring: bool = False
    provision_entries: list = field(default_factory=list)
    provision_sequence: Optional[int] = None
    bind_uid: bool = True
    protect: str = "none"
    apply_protection: bool = False
    programmer: Optional[str] = None


def _log(kind: str, message: str) -> None:
    print(f"[{kind}] {message}", flush=True)


class Flasher:
    def __init__(self, profile: Profile, options: Options, *, runner: Callable = subprocess.run,
                 open_transport: Optional[Callable] = None, confirm: Callable[[str], str] = input,
                 log: Callable[[str, str], None] = _log, sleep: Callable[[float], None] = time.sleep):
        self.profile = profile
        self.o = options
        self.log = log
        self.confirm = confirm
        self.sleep = sleep
        self.programmer = Programmer(profile, options.programmer, options.dry_run, runner, log)
        self.open_transport = open_transport or (lambda: lcrp.open_transport(self._port(), options.baud))
        self.caps: Optional[lcrp.Caps] = None
        self.sent_blob: Optional[bytes] = None
        self.board_reset = False  # the bootloader reset itself after FINISH
        self._keys = None

    # -- helpers ------------------------------------------------------------

    def _port(self) -> str:
        port = self.o.port or self.profile.recovery.get("port")
        if not port:
            raise FlashError("no recovery port: pass --port or set recovery.port in the profile")
        return port

    def _app_image(self) -> tuple[Path, bytes, signing.Image]:
        path = self.o.app or self.profile.app
        if path is None:
            raise FlashError("no application image: pass --app or set 'app' in the profile")
        data = path.read_bytes()
        try:
            data = lcrp.image_bytes(data)
            image = signing.parse_image(data)
        except (signing.SigningError, lcrp.RecoveryError) as error:
            raise FlashError(f"{path}: {error}") from error
        base = self.profile.slot_a_base
        if base is not None and image.fields["slot_base_addr"] != base:
            raise FlashError(f"{path.name} is linked for 0x{image.fields['slot_base_addr']:08X}; recovery "
                             f"installs slot A (0x{base:08X}): use the slot-A image")
        return path, data, image

    def _expected_key_ids(self) -> set:
        import launchcore_keyfile as keyfile
        return {signing.key_id(keyfile.parse_public_key_text(p.read_text())) for p in self.profile.public_keys}

    def check_signing(self, image: signing.Image, caps: Optional[lcrp.Caps]) -> None:
        """Refuse, before sending a byte, what the bootloader would refuse."""
        if caps is None:
            self.log("warn", "LCRP revision 1 bootloader: signing mode unknown; it decides at FINISH")
            return
        if caps.signing_mode == 0:
            self.log("warn", "NO-SIGN bench bootloader: it checks no signatures and runs any image "
                             f"(this one is {image.describe()}). Never fly it.")
            return
        if not image.signed:
            raise FlashError(f"the bootloader requires signed images (keys "
                             f"{', '.join(f'0x{k:08x}' for k in caps.key_ids)}) and this image is "
                             f"{image.describe()}: sign it with launchcore_sign.py image")
        if image.fields["signature_key_id"] not in caps.key_ids:
            raise FlashError(f"the image is signed with key 0x{image.fields['signature_key_id']:08x}, which this "
                             f"bootloader does not trust ({', '.join(f'0x{k:08x}' for k in caps.key_ids)})")
        expected = self._expected_key_ids() if self.profile.public_keys else set()
        if expected and not set(caps.key_ids) & expected:
            raise FlashError("the bootloader on the board trusts none of the profile's public keys; wrong "
                             "board or an old bootloader (flash the bootloader stage first)")

    def _keys_open(self):
        if self._keys is None:
            if self.o.key_file is None:
                raise FlashError("signed provisioning needs --key-file")
            try:
                import launchcore_keyfile as keyfile
                keyfile._crypto()
            except Exception as error:  # KeyFileError or ImportError
                raise FlashError(f"key file support unavailable: {error}") from error
            import launchcore_keystore as keystore
            source = keyfile.PassphraseSource(fd=self.o.passphrase_fd, file=self.o.passphrase_file)
            try:
                self._keys = keystore.open_keys(self.o.key_file, source, keystore.store_for(self.o.no_keyring))
            except keyfile.KeyFileError as error:
                raise FlashError(str(error)) from error
        return self._keys

    def close(self) -> None:
        if self._keys is not None:
            self._keys.wipe()
            self._keys = None
        if self.sent_blob is not None:
            self.sent_blob = None

    # -- stages -------------------------------------------------------------

    def stage_bootloader(self) -> None:
        path = self.o.bootloader or self.profile.bootloader_file
        if path is None:
            raise FlashError("no bootloader binary: pass --bootloader or set bootloader.file in the profile")
        if not self.o.dry_run or path.exists():
            size = path.stat().st_size
            is_hex = path.suffix.lower() == ".hex"
            if size == 0 or (not is_hex and self.profile.bootloader_max_size and size > self.profile.bootloader_max_size):
                raise FlashError(f"{path.name} is {size} bytes; the bootloader region holds "
                                 f"{self.profile.bootloader_max_size}")
        self.programmer.check_device()
        sectors = list(self.profile.erase_sectors)
        if self.o.erase_persist:
            sectors += self.profile.persist_sectors
            self.log("warn", f"also erasing the persistent store (sectors {self.profile.persist_sectors})")
        self.log("info", f"stage 1: bootloader over SWD; erasing metadata sectors {self.profile.erase_sectors} "
                         "so it starts in recovery")
        self.programmer.run(self.programmer.program_command(path, sectors), "programming the bootloader")

    def _session(self, port, need_recovery: bool = True) -> None:
        reset = None
        if not self.o.manual_reset:
            reset = self.programmer.reset_command()
        if self.o.dry_run:
            self.log("run", f"LCRP: wait up to {self.o.wait:g} s for the bootloader"
                     + (f" (reset: {' '.join(reset)})" if reset else " (press RESET)"))
            return
        ready = None
        proc = None
        if reset is not None and need_recovery:
            self.log("run", " ".join(shlex.quote(c) for c in reset))
            proc = subprocess.Popen(reset, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            ready = lambda: proc.poll() is not None  # noqa: E731
        elif need_recovery:
            self.log("step", f"press the board's RESET button (waiting up to {self.o.wait:g} s)")
        try:
            lcrp.wait_for_bootloader(port, self.o.wait, ready=ready, log=lambda m: self.log("info", m))
        finally:
            if proc is not None and proc.poll() is None:
                proc.wait(timeout=30)
        self.caps = lcrp.caps(port)
        self.log("ok", self.caps.describe() if self.caps else "LCRP revision 1 bootloader (no CAPS)")

    def stage_app(self, port) -> None:
        path, data, image = self._app_image()
        self.log("info", f"stage 2: {path.name} v{image.fields['version_major']}.{image.fields['version_minor']}."
                         f"{image.fields['version_patch']}, {len(data):,} bytes, {image.describe()}")
        if self.o.dry_run:
            self.log("run", f"LCRP: CAPS check, BEGIN {len(data)}, DATA x{(len(data) + 255) // 256}, FINISH "
                            "(stay in recovery)")
            return
        self.check_signing(image, self.caps)
        if self.caps is not None and self.caps.slot_a_base != image.fields["slot_base_addr"]:
            raise FlashError(f"the bootloader's slot A is 0x{self.caps.slot_a_base:08X}, the image is linked "
                             f"for 0x{image.fields['slot_base_addr']:08X}")
        stay = self.caps is not None and self.caps.finish_stay and \
            any(s in self.o.stages for s in ("provision", "verify"))
        lcrp.upload(port, data, progress=lcrp.make_progress_printer(), slot_base=self.profile.slot_a_base,
                    stay=stay)
        self.board_reset = not stay
        self.log("ok", "application installed and validated by the bootloader")

    def provision_inputs(self) -> tuple:
        """(entries, device UID or None, sequence or None, signer or None)."""
        entries_text = list(self.profile.provision.get("entries", [])) + list(self.o.provision_entries)
        if not entries_text:
            raise FlashError("nothing to provision: give --provision-entry or provision.entries in the profile")
        import launchcore_sign
        no_sign = self.caps is not None and self.caps.signing_mode == 0
        keys = None if no_sign and not any(":secret:" in e or "=secret:" in e for e in entries_text) \
            else self._keys_open()
        try:
            entries = [launchcore_sign.parse_entry(text, keys) for text in entries_text]
        except (signing.SigningError, ValueError) as error:
            raise FlashError(str(error)) from error
        uid = None
        if self.o.bind_uid and self.caps is not None and self.caps.has_device_uid:
            uid = self.caps.device_uid
        sequence = self.o.provision_sequence
        return entries, uid, sequence, (None if no_sign else keys)

    def stage_provision(self, port) -> None:
        if self.o.dry_run:
            self.log("run", "LCRP: PROV_STATUS, PROV_BEGIN, PROV_DATA..., PROV_COMMIT "
                            "(blob signed with the key file, bound to the MCU UID)")
            return
        if self.caps is None or not self.caps.provision:
            raise FlashError("this bootloader does not support provisioning (LCRP revision 2 with a "
                             "provisioning region is needed)")
        entries, uid, sequence, signer = self.provision_inputs()
        current = lcrp.provision_status(port)
        if sequence is None:
            sequence = (current.sequence + 1) if current.state == 1 else 1
        try:
            blob = signing.build_provision(entries, sequence, uid, signer, max_size=self.caps.provision_max)
        except signing.SigningError as error:
            raise FlashError(str(error)) from error
        self.log("info", f"stage 3: provisioning {len(entries)} entries, sequence {sequence}"
                         f"{', bound to UID ' + uid.hex() if uid else ''}, "
                         f"{'unsigned (no-sign bootloader)' if signer is None else 'signed'}")
        status = lcrp.provision(port, blob)
        self.sent_blob = blob
        self.log("ok", f"provisioning stored: {status.describe()}")

    def stage_verify(self, port) -> None:
        if self.o.dry_run:
            self.log("run", "LCRP: PROV_STATUS (digest check), RESET")
            return
        if self.sent_blob is not None:
            status = lcrp.provision_status(port)
            if status.state != 1 or status.sha256 != signing.provision_digest(self.sent_blob):
                raise FlashError("verification failed: the board's provisioning record differs from the blob sent")
            self.log("ok", "provisioning record verified (SHA-256)")
        if self.board_reset:
            self.log("ok", "the bootloader reset into the application after FINISH (revision 1: no stay)")
            return
        lcrp.require_ok(lcrp.transact(port, lcrp.OP_RESET), "RESET")
        self.log("ok", "board reset into the application; it confirms itself after its health checks")

    def stage_protect(self) -> None:
        level = self.o.protect
        if level == "none":
            return
        cfg = self.profile.protect
        plan = []
        if level in ("wrp", "rdp1", "rdp2"):
            if not cfg.get("wrp"):
                raise FlashError("profile has no protect.wrp option-byte assignments")
            plan.append(("WRP on the bootloader sectors", cfg["wrp"]))
        if level in ("rdp1", "rdp2"):
            if not cfg.get("rdp1"):
                raise FlashError("profile has no protect.rdp1 option-byte assignments")
            plan.append(("RDP level 1", cfg["rdp1"]))
        if level == "rdp2":
            if not cfg.get("allow_rdp2"):
                raise FlashError(f"RDP level 2 is not enabled for {self.profile.name}: it is IRREVERSIBLE (SWD "
                                 "disabled forever, option bytes frozen, no recovery if the bootloader breaks). "
                                 "Set protect.allow_rdp2 in the board profile only after that decision.")
            if not cfg.get("rdp2"):
                raise FlashError("profile has no protect.rdp2 option-byte assignments")
            plan.append(("RDP level 2 (IRREVERSIBLE)", cfg["rdp2"]))
        self.log("info", f"stage 5: protection plan for {self.profile.name} ({level}):")
        self.log("info", "  read back first: " + " ".join(self.programmer.show_option_bytes_command()))
        for what, assignments in plan:
            self.log("info", f"  {what}: " + " ".join(self.programmer.option_bytes_command(assignments)))
        if not self.o.apply_protection or self.o.dry_run:
            self.log("info", "dry run: nothing written (pass --apply-protection to apply, after reading "
                             "docs/security_model.md)")
            return
        # Every confirmation first, so a refused step never leaves the board
        # half-protected.
        for what, _ in plan:
            if what.startswith("RDP level 2"):
                phrase = f"PERMANENTLY LOCK {self.profile.name}"
                answer = self.confirm(f"RDP level 2 can never be undone: SWD is disabled for good and a broken "
                                      f"bootloader means a new MCU. Type '{phrase}' to continue: ")
                if answer.strip() != phrase:
                    raise FlashError("RDP level 2 not confirmed; nothing written")
            else:
                answer = self.confirm(f"Apply {what} to {self.profile.name}? Type 'yes': ")
                if answer.strip() != "yes":
                    raise FlashError(f"{what} not confirmed; nothing written")
        self.programmer.check_device()
        self.programmer.run(self.programmer.show_option_bytes_command(), "reading option bytes")
        for what, assignments in plan:
            self.programmer.run(self.programmer.option_bytes_command(assignments), what)
        self.programmer.run(self.programmer.show_option_bytes_command(), "reading option bytes back")
        self.log("ok", "protection applied; power-cycle the board and read the option bytes again")

    def run(self) -> None:
        stages = self.o.stages
        try:
            if "bootloader" in stages:
                self.stage_bootloader()
                if not self.o.dry_run:
                    self.sleep(0.5)  # let the bootloader reach its recovery loop
            lcrp_stages = [s for s in ("app", "provision", "verify") if s in stages]
            if lcrp_stages:
                if self.o.dry_run:
                    self._session(None)
                    for stage in lcrp_stages:
                        getattr(self, f"stage_{stage}")(None)
                else:
                    with self.open_transport() as port:
                        lcrp._drain(port)
                        self._session(port)
                        for stage in lcrp_stages:
                            getattr(self, f"stage_{stage}")(port)
            if "protect" in stages:
                self.stage_protect()
        except (lcrp.RecoveryError, TimeoutError) as error:
            raise FlashError(str(error)) from error
        finally:
            self.close()


def parse_stages(text: str, protect: str) -> tuple:
    if text == "all":
        stages = ["bootloader", "app", "provision", "verify"]
    elif text == "lcrp":
        stages = ["app", "provision", "verify"]
    else:
        stages = [s.strip() for s in text.split(",") if s.strip()]
        unknown = [s for s in stages if s not in STAGES]
        if unknown:
            raise FlashError(f"unknown stage(s) {', '.join(unknown)}; use {', '.join(STAGES)}, all or lcrp")
    if protect != "none" and "protect" not in stages:
        stages.append("protect")
    return tuple(stages)


def make_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                     formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    parser.add_argument("--profile", required=True, type=Path, help="board profile (JSON)")
    parser.add_argument("--stage", default="all",
                        help="all (default: bootloader,app,provision,verify), lcrp (app,provision,verify), or a "
                             "comma list of bootloader, app, provision, verify, protect")
    parser.add_argument("--dry-run", action="store_true", help="print the commands and steps; touch nothing")
    parser.add_argument("--app", type=Path, help="slot-A image (overrides the profile)")
    parser.add_argument("--bootloader", type=Path, help="bootloader binary (overrides the profile)")
    parser.add_argument("--port", help="recovery serial port (overrides the profile)")
    parser.add_argument("--baud", type=int, default=None)
    parser.add_argument("--wait", type=float, default=None, help="seconds to wait for the bootloader")
    parser.add_argument("--manual-reset", action="store_true", help="press RESET by hand instead of SWD reset")
    parser.add_argument("--erase-persist", action="store_true",
                        help="also erase the persistent store (calibration/settings) in stage 1")
    parser.add_argument("--programmer-cli", help="STM32_Programmer_CLI / openocd executable")
    parser.add_argument("--key-file", type=Path, help="encrypted key file for signed provisioning")
    parser.add_argument("--passphrase-fd", type=int)
    parser.add_argument("--passphrase-file", type=Path)
    parser.add_argument("--no-keyring", action="store_true",
                        help="do not use a passphrase stored in the OS password store "
                             "(launchcore_keys.py remember; also LAUNCHCORE_NO_KEYRING=1)")
    parser.add_argument("--provision-entry", action="append", default=[], metavar="TAG=KIND:VALUE",
                        help="provisioning entry (see launchcore_sign.py provision); repeatable")
    parser.add_argument("--provision-sequence", type=lambda t: int(t, 0),
                        help="default: one more than the board's current sequence")
    parser.add_argument("--no-bind-uid", action="store_true", help="do not bind the blob to the MCU UID")
    parser.add_argument("--protect", choices=PROTECT_LEVELS, default="none",
                        help="add the protection stage (plan only unless --apply-protection)")
    parser.add_argument("--apply-protection", action="store_true",
                        help="write the option bytes (typed confirmation; RDP 2 needs the profile's allow_rdp2)")
    return parser


def main(argv: Optional[list] = None) -> int:
    args = make_parser().parse_args(argv)
    try:
        profile = Profile.load(args.profile)
        options = Options(
            stages=parse_stages(args.stage, args.protect), dry_run=args.dry_run, app=args.app,
            bootloader=args.bootloader, port=args.port,
            baud=args.baud or int(profile.recovery.get("baud", 115200)),
            wait=args.wait if args.wait is not None else float(profile.recovery.get("wait", 30)),
            manual_reset=args.manual_reset, erase_persist=args.erase_persist, key_file=args.key_file,
            passphrase_fd=args.passphrase_fd, passphrase_file=args.passphrase_file, no_keyring=args.no_keyring,
            provision_entries=args.provision_entry, provision_sequence=args.provision_sequence,
            bind_uid=not args.no_bind_uid, protect=args.protect, apply_protection=args.apply_protection,
            programmer=args.programmer_cli)
        if not args.dry_run and any(s in options.stages for s in ("app", "provision", "verify")):
            # Everything a later stage needs is made importable now: the
            # bootstrap may re-execute this script, which must not happen
            # after stage 1 has run.
            from launchcore_venv import ensure, BootstrapError
            modules = ["serial"] + (["cryptography"] if args.key_file or profile.public_keys else [])
            import launchcore_keystore as keystore
            if (args.key_file and "provision" in options.stages and not keystore.disabled(args.no_keyring)
                    and not keystore.has_explicit_passphrase(args.passphrase_fd, args.passphrase_file)):
                modules.append("keyring")  # the passphrase may be in the OS password store
            try:
                ensure(modules, __file__, argv)
            except BootstrapError as error:
                raise FlashError(str(error)) from error
        Flasher(profile, options).run()
    except FlashError as error:
        print(f"launchcore_flash: {error}", file=sys.stderr)
        return 1
    except lcrp.TransportUnavailable as error:
        print(f"launchcore_flash: {error}", file=sys.stderr)
        return 2
    except OSError as error:
        print(f"launchcore_flash: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
