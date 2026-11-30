#!/usr/bin/env python3
"""Prove that code sections of a linked ARM ELF never reach forbidden memory.

An execute-in-place application that programs its own flash runs the
programming routines from RAM (for example ``.itcm_text``) while the flash is
out of memory-mapped mode; one instruction fetch from the flash then faults or
hangs. This tool disassembles the given sections with ``objdump`` and fails if
anything in them can transfer control to, or point into, a forbidden address
range:

* direct branches and calls (``b``/``bl``/``blx``/``cbz``/``cbnz``, any
  condition or width) whose target is forbidden;
* branches to linker veneers whose destination is forbidden (the veneer is
  followed wherever it was placed);
* PC-relative word loads (``ldr``/``ldr.w``) whose literal value is a
  forbidden address -- this covers ``-mlong-calls`` sequences and veneers
  inside the section (``ldr.w pc, [pc]``);
* literal-pool words (``.word``) and ``movw``/``movt`` pairs holding a
  forbidden address;
* register-indirect branches (``bx rN``/``blx rN``/``mov pc, rN``/
  ``ldr pc, [rN]``/``ldm rN, {.., pc}``), which cannot be checked
  statically, unless ``--allow-register-branches`` is given. Returns are
  always allowed: ``bx lr``, ``pop {.., pc}`` (also printed as
  ``ldm``/``ldmia``/``ldmfd sp!, {.., pc}``) and ``ldr{.w} pc, [sp], #4``
  (the single-register encoding of ``pop {pc}``). Other loads of PC from the
  stack (no writeback, pre-indexed, a step other than 4, ``ldmdb``) are not
  returns and are reported.

With ``--self-contained`` every direct branch target must also lie inside the
checked sections themselves.

Thumb (Cortex-M) code is assumed. Exit status: 0 clean, 1 offenders found,
2 usage or tool error.

Example::

    tools/check_section_isolation.py build/app.elf --section .itcm_text \\
        --forbid 0x90000000-0x9FFFFFFF --require-symbol hb_flash_program_page
"""
from __future__ import annotations

import argparse
import bisect
import os
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass, field

FUNC_RE = re.compile(r"^([0-9a-f]+) <(.+)>:\s*$")
DIRECT_BRANCH_RE = re.compile(
    r"^(?:b|bl|blx)(?:eq|ne|cs|cc|hs|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?(?:\.n|\.w)?$|^cbn?z(?:\.n)?$"
)
HEX_TARGET_RE = re.compile(r"(?:^|,\s*)(?:0x)?([0-9a-f]+)(?:\s+<([^>]+)>)?\s*$")
REG_RE = r"(?:r\d{1,2}|ip|sp|fp|sl|sb)"
PC_LOAD_RE = re.compile(r"^(\w+),\s*\[pc(?:,\s*#(-?(?:0x)?[0-9a-f]+))?\]", re.I)
SECTION_HDR_RE = re.compile(r"^\s*\d+\s+(\S+)\s+([0-9a-f]{8})\s+([0-9a-f]{8})\s+([0-9a-f]{8})")
DUMP_RE = re.compile(r"^\s*([0-9a-f]+)((?: [0-9a-f]{2,8}){1,4})")
SYM_RE = re.compile(r"^([0-9a-f]{8}) (.{7}) (\S+)\s+([0-9a-f]{8})\s+(.+)$")


@dataclass(frozen=True)
class AddrRange:
    lo: int
    hi: int  # inclusive

    def __contains__(self, value: int) -> bool:
        return self.lo <= value <= self.hi

    def __str__(self) -> str:
        return f"0x{self.lo:08x}-0x{self.hi:08x}"


@dataclass
class Offender:
    section: str
    where: str
    addr: int
    text: str
    reason: str

    def __str__(self) -> str:
        return f"{self.section}: {self.where} @ 0x{self.addr:08x}: {self.text}: {self.reason}"


@dataclass
class Insn:
    addr: int
    func: str
    func_addr: int
    mnemonic: str
    operands: str
    comment: str

    @property
    def where(self) -> str:
        off = self.addr - self.func_addr
        return f"{self.func}+0x{off:x}" if off else self.func

    @property
    def text(self) -> str:
        return f"{self.mnemonic} {self.operands}".strip()


@dataclass
class Config:
    forbid: list[AddrRange]
    allow_literals: list[AddrRange] = field(default_factory=list)
    allow_symbols: set[str] = field(default_factory=set)
    allow_register_branches: bool = False
    self_contained: bool = False


def parse_int(text: str) -> int:
    return int(text, 0)


def parse_range(text: str) -> AddrRange:
    if "-" in text.lstrip("-"):
        lo_s, hi_s = text.split("-", 1)
        lo, hi = parse_int(lo_s), parse_int(hi_s)
    elif "+" in text:
        lo_s, size_s = text.split("+", 1)
        lo = parse_int(lo_s)
        hi = lo + parse_int(size_s) - 1
    else:
        lo = hi = parse_int(text)
    if hi < lo:
        raise argparse.ArgumentTypeError(f"empty range {text!r}")
    return AddrRange(lo, hi)


def parse_disassembly(text: str) -> list[Insn]:
    """Parse ``objdump -d`` output into instructions tagged with their symbol."""
    insns: list[Insn] = []
    func, func_addr = "?", 0
    for line in text.splitlines():
        m = FUNC_RE.match(line)
        if m:
            func_addr, func = int(m.group(1), 16), m.group(2)
            continue
        parts = line.split("\t")
        if len(parts) < 3 or not parts[0].strip().endswith(":"):
            continue
        try:
            addr = int(parts[0].strip()[:-1], 16)
        except ValueError:
            continue
        mnemonic = parts[2].strip().lower()
        rest = "\t".join(parts[3:])
        comment = ""
        for marker in ("@", ";"):
            if marker in rest:
                rest, comment = rest.split(marker, 1)
                break
        insns.append(Insn(addr, func, func_addr, mnemonic, rest.strip(), comment.strip()))
    return insns


def parse_section_headers(text: str) -> dict[str, AddrRange]:
    sections = {}
    for line in text.splitlines():
        m = SECTION_HDR_RE.match(line)
        if m:
            size, vma = int(m.group(2), 16), int(m.group(3), 16)
            if size:
                sections[m.group(1)] = AddrRange(vma, vma + size - 1)
    return sections


def parse_contents(text: str) -> dict[int, int]:
    """Parse ``objdump -s`` output into an address -> byte map."""
    data: dict[int, int] = {}
    for line in text.splitlines():
        m = DUMP_RE.match(line)
        if not m:
            continue
        addr = int(m.group(1), 16)
        for group in m.group(2).split():
            for i in range(0, len(group), 2):
                data[addr] = int(group[i:i + 2], 16)
                addr += 1
    return data


class Symbols:
    def __init__(self, table: str):
        entries = []
        for line in table.splitlines():
            m = SYM_RE.match(line)
            if not m:
                continue
            name = m.group(5).strip()
            flags = m.group(2)
            if name.startswith("$") or "d" in flags[5:6] or "f" in flags[6:7]:
                continue  # mapping, section and file symbols
            entries.append((int(m.group(1), 16) & ~1, name))
        entries.sort()
        self._addrs = [a for a, _ in entries]
        self._names = [n for _, n in entries]

    def describe(self, value: int) -> str:
        i = bisect.bisect_right(self._addrs, value) - 1
        if i < 0:
            return f"0x{value:08x}"
        off = value - self._addrs[i]
        name = self._names[i]
        return f"0x{value:08x} <{name}{'+0x%x' % off if off else ''}>"

    def name_at(self, value: int) -> str | None:
        i = bisect.bisect_right(self._addrs, value) - 1
        return self._names[i] if i >= 0 else None

    def exact(self, value: int) -> bool:
        i = bisect.bisect_left(self._addrs, value)
        return i < len(self._addrs) and self._addrs[i] == value


def literal_address(insn: Insn) -> int | None:
    m = PC_LOAD_RE.match(insn.operands)
    if not m:
        return None
    imm = parse_int(m.group(2)) if m.group(2) else 0
    return ((insn.addr + 4) & ~3) + imm


def read_word(data: dict[int, int], addr: int) -> int | None:
    try:
        return data[addr] | (data[addr + 1] << 8) | (data[addr + 2] << 16) | (data[addr + 3] << 24)
    except KeyError:
        return None


def direct_target(insn: Insn) -> tuple[int, str | None] | None:
    if not DIRECT_BRANCH_RE.match(insn.mnemonic):
        return None
    m = HEX_TARGET_RE.search(insn.operands)
    if not m:
        return None
    return int(m.group(1), 16), m.group(2)


def _base_mnemonic(mnemonic: str) -> str:
    return re.sub(r"(eq|ne|cs|cc|hs|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?(\.n|\.w)?$", "", mnemonic.lower())


def _reglist_has_pc(ops: str) -> bool:
    m = re.search(r"\{([^}]*)\}", ops)
    return bool(m) and "pc" in m.group(1).split(",")


def is_return(insn: Insn) -> bool:
    """True for the function-return forms that pop the saved LR into PC.

    That is ``bx lr``, ``pop {..., pc}`` and its synonyms ``ldm``/``ldmia``/
    ``ldmfd sp!, {..., pc}`` (base SP, increment-after, with writeback), and
    ``ldr{.w} pc, [sp], #4`` -- the T4 single-register encoding of
    ``pop {pc}`` that objdump prints as an ``ldr``. Any condition suffix is
    accepted (a conditional return inside an IT block is still a return).

    Everything else that loads PC from memory is *not* a return: a different
    base register, no writeback (``[sp]``, ``[sp, #4]``), pre-indexed
    (``[sp, #-4]!``), a post-increment other than 4 (``[sp], #8`` skips a
    stack word and is never emitted for a return), ``ldmdb``, or an
    ``ldm`` without ``sp!``. Those stay register-indirect branches.
    """
    ops = insn.operands.lower().replace(" ", "").replace("\t", "")
    base = _base_mnemonic(insn.mnemonic)
    if base == "bx" and ops == "lr":
        return True
    if base == "pop":
        return _reglist_has_pc(ops)
    if base in ("ldm", "ldmia", "ldmfd"):
        return ops.startswith("sp!,") and _reglist_has_pc(ops)
    if base == "ldr":
        return re.fullmatch(r"pc,\[sp\],#(?:4|0x0*4)", ops) is not None
    return False


def is_register_branch(insn: Insn) -> bool:
    """True for a control transfer whose target is not statically known.

    Returns (see :func:`is_return`) are excluded; PC-relative literal loads
    into PC (``ldr pc, [pc, #n]``) are checked through their literal instead.
    """
    if is_return(insn):
        return False
    ops = insn.operands.lower().replace(" ", "").replace("\t", "")
    base = _base_mnemonic(insn.mnemonic)
    if base in ("bx", "blx") and re.fullmatch(REG_RE, ops):
        return True
    if base == "mov" and ops.startswith("pc,"):
        return True
    if base == "ldr" and ops.startswith("pc,") and not ops.startswith("pc,[pc"):
        return True
    if base in ("pop", "ldm", "ldmia", "ldmfd", "ldmdb", "ldmea") and _reglist_has_pc(ops):
        return True
    return False


class Checker:
    def __init__(self, cfg: Config, sections: dict[str, AddrRange], symbols: Symbols, follow=None):
        self.cfg = cfg
        self.sections = sections
        self.symbols = symbols
        self.follow = follow  # callable(addr) -> list[Insn], data map, for veneers outside the sections
        self.checked: list[AddrRange] = []

    def forbidden(self, value: int) -> AddrRange | None:
        for r in self.cfg.forbid:
            if value in r:
                return r
        return None

    def literal_allowed(self, value: int) -> bool:
        if any(value in r for r in self.cfg.allow_literals):
            return True
        name = self.symbols.name_at(value)
        return name in self.cfg.allow_symbols if name else False

    def inside_checked(self, value: int) -> bool:
        return any(value in r for r in self.checked)

    def check_target(self, section: str, insn: Insn, target: int, what: str) -> Offender | None:
        name = self.symbols.name_at(target)
        if name in self.cfg.allow_symbols:
            return None
        r = self.forbidden(target)
        if r is not None:
            return Offender(section, insn.where, insn.addr, insn.text,
                            f"{what} to {self.symbols.describe(target)} in forbidden range {r}")
        if self.cfg.self_contained and not self.inside_checked(target):
            return Offender(section, insn.where, insn.addr, insn.text,
                            f"{what} to {self.symbols.describe(target)} outside the checked sections")
        return None

    def check(self, section: str, insns: list[Insn], data: dict[int, int]) -> list[Offender]:
        out: list[Offender] = []
        literal_slots: set[int] = set()
        movw: dict[str, int] = {}
        current_func = None
        callers: dict[int, list[str]] = {}
        for insn in insns:
            t = direct_target(insn)
            if t is not None:
                callers.setdefault(t[0] & ~1, []).append(insn.where)
        for insn in insns:
            if insn.func != current_func:
                current_func, movw = insn.func, {}
            veneer = "veneer" in insn.func
            if insn.mnemonic == ".word":
                continue  # handled after the loads so a load reports its literal first
            t = direct_target(insn)
            if t is not None:
                target, _ = t
                bad = self.check_target(section, insn, target & ~1, "branch")
                if bad:
                    out.append(bad)
                elif not self.inside_checked(target) and self.follow is not None:
                    name = self.symbols.name_at(target) or ""
                    if "veneer" in name and self.symbols.exact(target & ~1):
                        for v in self.check_external_veneer(section, insn, target & ~1):
                            out.append(v)
                continue
            lit = literal_address(insn)
            if lit is not None and insn.mnemonic.split(".")[0] in ("ldr",):
                literal_slots.add(lit)
                value = read_word(data, lit)
                if value is None:
                    continue
                dest = insn.operands.split(",")[0].strip().lower()
                target = value & ~1
                if dest == "pc":
                    what = "veneer jump" if veneer else "long jump"
                    bad = self.check_target(section, insn, target, what)
                    if bad:
                        if callers.get(insn.func_addr):
                            bad.reason += f" (called from {', '.join(callers[insn.func_addr])})"
                        out.append(bad)
                elif self.forbidden(target) and not self.literal_allowed(target):
                    out.append(Offender(section, insn.where, insn.addr, insn.text,
                                        f"literal 0x{value:08x} -> {self.symbols.describe(target)} "
                                        f"in forbidden range {self.forbidden(target)}"))
                continue
            if is_register_branch(insn):
                if not self.cfg.allow_register_branches:
                    out.append(Offender(section, insn.where, insn.addr, insn.text,
                                        "register-indirect branch cannot be checked"))
                continue
            base = insn.mnemonic.split(".")[0]
            if base in ("movw", "movt"):
                m = re.match(r"(\w+),\s*#(\d+|0x[0-9a-f]+)", insn.operands, re.I)
                if m:
                    reg, imm = m.group(1).lower(), parse_int(m.group(2))
                    if base == "movw":
                        movw[reg] = imm
                    elif reg in movw:
                        value = (imm << 16) | movw.pop(reg)
                        target = value & ~1
                        if self.forbidden(target) and not self.literal_allowed(target):
                            out.append(Offender(section, insn.where, insn.addr, insn.text,
                                                f"movw/movt constant {self.symbols.describe(target)} "
                                                f"in forbidden range {self.forbidden(target)}"))
        for insn in insns:
            if insn.mnemonic != ".word" or insn.addr in literal_slots:
                continue
            try:
                value = parse_int(insn.operands.split()[0])
            except (ValueError, IndexError):
                continue
            target = value & ~1
            r = self.forbidden(target)
            if r is not None and not self.literal_allowed(target):
                out.append(Offender(section, insn.where, insn.addr, insn.text,
                                    f"data word -> {self.symbols.describe(target)} in forbidden range {r}"))
        return out

    def check_external_veneer(self, section: str, caller: Insn, addr: int) -> list[Offender]:
        """Follow a veneer placed outside the checked sections to its destination."""
        insns, data = self.follow(addr)
        out = []
        regs: dict[str, int] = {}
        for insn in insns:
            if insn.func != insns[0].func:
                break
            target = None
            lit = literal_address(insn)
            t = direct_target(insn)
            base = insn.mnemonic.split(".")[0]
            if lit is not None and insn.operands.lower().startswith("pc"):
                value = read_word(data, lit)
                target = None if value is None else value & ~1
            elif t is not None:
                target = t[0] & ~1
            elif base in ("movw", "movt"):
                m = re.match(r"(\w+),\s*#(\d+|0x[0-9a-f]+)", insn.operands, re.I)
                if m:
                    reg, imm = m.group(1).lower(), parse_int(m.group(2))
                    regs[reg] = imm if base == "movw" else ((imm << 16) | (regs.get(reg, 0) & 0xFFFF))
            elif base in ("bx", "blx") and insn.operands.strip().lower() in regs:
                target = regs[insn.operands.strip().lower()] & ~1
            if target is None:
                continue
            bad = self.check_target(section, caller, target, f"call through veneer {insn.func}")
            if bad:
                out.append(bad)
            break
        return out


def find_objdump(explicit: str | None) -> str | None:
    for cand in (explicit, os.environ.get("OBJDUMP"), "arm-none-eabi-objdump"):
        if not cand:
            continue
        path = shutil.which(cand) or (cand if os.path.isfile(cand) else None)
        if path:
            return path
    return None


def run(tool: str, *args: str) -> str:
    return subprocess.run([tool, *args], capture_output=True, text=True, check=True).stdout


def check_elf(elf: str, objdump: str, section_names: list[str], cfg: Config,
              require_symbols: list[str] | None = None) -> tuple[list[Offender], list[str]]:
    """Return (offenders, errors) for the given ELF."""
    errors: list[str] = []
    sections = parse_section_headers(run(objdump, "-h", elf))
    symbols = Symbols(run(objdump, "-t", elf))

    def follow(addr: int):
        dis = run(objdump, "-d", f"--start-address=0x{addr:x}", f"--stop-address=0x{addr + 16:x}", elf)
        dump = run(objdump, "-s", f"--start-address=0x{addr:x}", f"--stop-address=0x{addr + 16:x}", elf)
        return parse_disassembly(dis), parse_contents(dump)

    checker = Checker(cfg, sections, symbols, follow)
    present = [s for s in section_names if s in sections]
    for s in section_names:
        if s not in sections:
            errors.append(f"{elf}: section {s} not found or empty")
    checker.checked = [sections[s] for s in present]

    offenders: list[Offender] = []
    seen_funcs: set[str] = set()
    for s in present:
        dis = run(objdump, "-d", "-j", s, elf)
        insns = parse_disassembly(dis)
        seen_funcs.update(i.func for i in insns)
        data = parse_contents(run(objdump, "-s", "-j", s, elf))
        offenders.extend(checker.check(s, insns, data))
    for name in require_symbols or []:
        if name not in seen_funcs:
            errors.append(f"{elf}: required symbol {name} is not in {', '.join(section_names)}")
    return offenders, errors


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("elf", nargs="+", help="linked ELF file(s)")
    ap.add_argument("--section", "-j", action="append", required=True,
                    help="section that must be self-contained (repeatable), e.g. .itcm_text")
    ap.add_argument("--forbid", action="append", default=[], type=parse_range,
                    help="forbidden range LO-HI (inclusive) or LO+SIZE, repeatable")
    ap.add_argument("--self-contained", action="store_true",
                    help="every direct branch must also target the checked sections")
    ap.add_argument("--allow-register-branches", action="store_true",
                    help="do not reject bx/blx through a register")
    ap.add_argument("--allow-literal", action="append", default=[], type=parse_range,
                    help="literal value or range that is data, not code (e.g. a flash base address)")
    ap.add_argument("--allow-symbol", action="append", default=[],
                    help="target symbol that may be referenced (repeatable)")
    ap.add_argument("--require-symbol", action="append", default=[],
                    help="function that must be present in the checked sections")
    ap.add_argument("--objdump", help="objdump to use (default: $OBJDUMP or arm-none-eabi-objdump)")
    args = ap.parse_args(argv)

    if not args.forbid and not args.self_contained:
        ap.error("give at least one --forbid range or --self-contained")
    objdump = find_objdump(args.objdump)
    if objdump is None:
        print("check_section_isolation: arm-none-eabi-objdump not found (use --objdump)", file=sys.stderr)
        return 2
    cfg = Config(forbid=args.forbid, allow_literals=args.allow_literal,
                 allow_symbols=set(args.allow_symbol),
                 allow_register_branches=args.allow_register_branches,
                 self_contained=args.self_contained)
    status = 0
    for elf in args.elf:
        try:
            offenders, errors = check_elf(elf, objdump, args.section, cfg, args.require_symbol)
        except (OSError, subprocess.CalledProcessError) as exc:
            print(f"check_section_isolation: {elf}: {exc}", file=sys.stderr)
            return 2
        for e in errors:
            print(e, file=sys.stderr)
        for o in offenders:
            print(f"{elf}: {o}", file=sys.stderr)
        if errors or offenders:
            status = 1
        else:
            print(f"{elf}: {', '.join(args.section)} isolated")
    return status


if __name__ == "__main__":
    sys.exit(main())
