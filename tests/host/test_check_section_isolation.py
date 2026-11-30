"""tools/check_section_isolation.py against synthetic Cortex-M7 ELFs.

The ELF tests build tiny programs with arm-none-eabi-gcc and skip cleanly when
the toolchain is not installed; the parser tests run everywhere.
"""
import importlib.util
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools/check_section_isolation.py"

spec = importlib.util.spec_from_file_location("check_section_isolation", TOOL)
iso = importlib.util.module_from_spec(spec)
sys.modules["check_section_isolation"] = iso
spec.loader.exec_module(iso)

GCC = shutil.which("arm-none-eabi-gcc")
OBJDUMP = shutil.which("arm-none-eabi-objdump")
needs_toolchain = pytest.mark.skipif(GCC is None or OBJDUMP is None,
                                     reason="needs arm-none-eabi-gcc and arm-none-eabi-objdump")

FLASH_RANGE = "0x90000000-0x9FFFFFFF"

LINKER = """
ENTRY(_start)
MEMORY {{
  ITCM (rwx)  : ORIGIN = 0x00000000, LENGTH = 64K
  NEAR (rwx)  : ORIGIN = 0x00100000, LENGTH = 64K
  DTCM (rw)   : ORIGIN = 0x20000000, LENGTH = 64K
  FLASH (rx)  : ORIGIN = {flash}, LENGTH = 1M
}}
SECTIONS {{
  .text : {{ *(.text*) *(.rodata*) }} > FLASH
  .ARM.exidx : {{ *(.ARM.exidx*) }} > FLASH
  .itcm_text : {{ . = . + 0x100; *(.itcm_text*) }} > ITCM AT> FLASH
  .near_text : {{ *(.near_text*) }} > NEAR AT> FLASH
  .data : {{ *(.data*) }} > DTCM AT> FLASH
  .bss : {{ *(.bss*) *(COMMON) }} > DTCM
}}
"""

PRELUDE = """
#define ITCM __attribute__((section(".itcm_text"), noinline))
#define NEAR __attribute__((section(".near_text"), noinline))
__attribute__((noinline)) int flash_fn(int x) { return x * 3 + 1; }
const int flash_table[4] = {1, 2, 3, 4};
ITCM int itcm_leaf(int x) { return x + 1; }
"""


def build(tmp_path: Path, body: str, flash: str = "0x90000000", extra=()) -> Path:
    src = tmp_path / "t.c"
    src.write_text(PRELUDE + body + "\nvoid _start(void) { for (;;) {} }\n")
    ld = tmp_path / "t.ld"
    ld.write_text(LINKER.format(flash=flash))
    elf = tmp_path / "t.elf"
    subprocess.run([GCC, "-mcpu=cortex-m7", "-mthumb", "-O2", "-nostdlib", "-nostartfiles",
                    "-Wl,--no-warn-rwx-segments", *extra, "-T", str(ld), str(src), "-o", str(elf)],
                   check=True, capture_output=True, text=True)
    return elf


def check(elf: Path, *args: str):
    return subprocess.run([sys.executable, str(TOOL), str(elf), "--objdump", OBJDUMP, *args],
                          capture_output=True, text=True)


@needs_toolchain
def test_clean_itcm_code_passes(tmp_path):
    elf = build(tmp_path, """
ITCM int itcm_ok(int x) { return itcm_leaf(x) * 2; }
ITCM int itcm_loop(volatile int *p) { int n = 0; while (*p) { n = itcm_ok(n); } return n; }
int main(volatile int *p) { return itcm_loop(p) + flash_fn(1); }
""")
    r = check(elf, "-j", ".itcm_text", "--forbid", FLASH_RANGE, "--require-symbol", "itcm_ok")
    assert r.returncode == 0, r.stderr
    assert ".itcm_text isolated" in r.stdout


@needs_toolchain
def test_direct_call_into_forbidden_range_fails(tmp_path):
    # Flash within bl range of ITCM: a plain bl, no veneer.
    elf = build(tmp_path, """
ITCM int itcm_calls_flash(int x) { return flash_fn(x) + 1; }
""", flash="0x00200000")
    r = check(elf, "-j", ".itcm_text", "--forbid", "0x00200000-0x002FFFFF")
    assert r.returncode == 1
    assert "itcm_calls_flash" in r.stderr
    assert "branch to 0x00200000 <flash_fn>" in r.stderr


@needs_toolchain
def test_literal_pointer_into_flash_fails(tmp_path):
    elf = build(tmp_path, """
ITCM int itcm_reads_flash(int i) { return flash_table[i]; }
""")
    r = check(elf, "-j", ".itcm_text", "--forbid", FLASH_RANGE)
    assert r.returncode == 1
    assert "itcm_reads_flash" in r.stderr
    assert "<flash_table>" in r.stderr and "literal" in r.stderr
    # Declared data may be allowed explicitly.
    ok = check(elf, "-j", ".itcm_text", "--forbid", FLASH_RANGE, "--allow-symbol", "flash_table")
    assert ok.returncode == 0, ok.stderr


@needs_toolchain
def test_far_call_through_linker_veneer_fails(tmp_path):
    elf = build(tmp_path, """
ITCM int itcm_calls_flash(int x) { return flash_fn(x) + 1; }
""")
    r = check(elf, "-j", ".itcm_text", "--forbid", FLASH_RANGE)
    assert r.returncode == 1
    assert "__flash_fn_veneer" in r.stderr
    assert "veneer jump to 0x90000000 <flash_fn>" in r.stderr


@needs_toolchain
def test_long_calls_fail_on_literal_and_register_branch(tmp_path):
    elf = build(tmp_path, """
ITCM int itcm_calls_flash(int x) { return flash_fn(x) + 1; }
""", extra=("-mlong-calls",))
    r = check(elf, "-j", ".itcm_text", "--forbid", FLASH_RANGE)
    assert r.returncode == 1
    assert "register-indirect branch" in r.stderr
    assert "literal 0x90000001 -> 0x90000000 <flash_fn>" in r.stderr
    relaxed = check(elf, "-j", ".itcm_text", "--forbid", FLASH_RANGE, "--allow-register-branches")
    assert relaxed.returncode == 1
    assert "register-indirect" not in relaxed.stderr and "<flash_fn>" in relaxed.stderr


@needs_toolchain
def test_function_pointer_call_is_rejected(tmp_path):
    elf = build(tmp_path, """
typedef int (*fp)(int);
ITCM int itcm_indirect(fp f) { return f(3) + 1; }
""")
    r = check(elf, "-j", ".itcm_text", "--forbid", FLASH_RANGE)
    assert r.returncode == 1
    assert "itcm_indirect" in r.stderr and "register-indirect" in r.stderr


@needs_toolchain
def test_self_contained_and_multiple_sections(tmp_path):
    elf = build(tmp_path, """
NEAR int near_fn(int x) { return x ^ 5; }
ITCM int itcm_calls_near(int x) { return near_fn(x) + 1; }
""")
    assert check(elf, "-j", ".itcm_text", "--forbid", FLASH_RANGE).returncode == 0
    r = check(elf, "-j", ".itcm_text", "--self-contained")
    assert r.returncode == 1 and "outside the checked sections" in r.stderr
    both = check(elf, "-j", ".itcm_text", "-j", ".near_text", "--self-contained", "--forbid", FLASH_RANGE)
    assert both.returncode == 0, both.stderr


@needs_toolchain
def test_missing_section_or_symbol_fails(tmp_path):
    elf = build(tmp_path, "ITCM int itcm_ok(int x) { return itcm_leaf(x); }\n")
    r = check(elf, "-j", ".ramfunc", "--forbid", FLASH_RANGE)
    assert r.returncode == 1 and ".ramfunc not found" in r.stderr
    r = check(elf, "-j", ".itcm_text", "--forbid", FLASH_RANGE, "--require-symbol", "hb_flash_program_page")
    assert r.returncode == 1 and "hb_flash_program_page" in r.stderr


def test_requires_a_rule(tmp_path):
    r = subprocess.run([sys.executable, str(TOOL), str(tmp_path / "x.elf"), "-j", ".itcm_text"],
                       capture_output=True, text=True)
    assert r.returncode == 2 and "--forbid" in r.stderr


# --------------------------------------------------------------- parser only

SAMPLE = """
t.elf:     file format elf32-littlearm


Disassembly of section .itcm_text:

00000100 <crit>:
 100:\tf3ef 8010 \tmrs\tr0, PRIMASK
 104:\tb672      \tcpsid\ti
 106:\tf000 b803 \tb.w\t110 <leaf>
 10a:\td0f9      \tbeq.n\t100 <crit>
 10c:\tf244 5367 \tmovw\tr3, #17767\t@ 0x4567
 110:\tf2c9 0301 \tmovt\tr3, #36865\t@ 0x9001
 114:\t4718      \tbx\tr3
 116:\t4770      \tbx\tlr
 118:\t4b01      \tldr\tr3, [pc, #4]\t@ (120 <crit+0x20>)
 11a:\tbd08      \tpop\t{r3, pc}
 11c:\t90000000 \t.word\t0x90000000
 120:\t00000111 \t.word\t0x00000111

00000124 <__far_veneer>:
 124:\tf85f f000 \tldr.w\tpc, [pc]\t@ 128 <__far_veneer+0x4>
 128:\t90000401 \t.word\t0x90000401
"""

CONTENTS = """
Contents of section .itcm_text:
 0118 014b08bd 00000090 11010000 5ff800f0  .K.........._...
 0128 01040090                             ....
"""

SYMS = """
SYMBOL TABLE:
00000000 l    d  .itcm_text\t00000000 .itcm_text
00000000 l    df *ABS*\t00000000 t.c
00000100 g     F .itcm_text\t00000024 crit
00000110 g     F .itcm_text\t00000002 leaf
00000124 l     F .itcm_text\t00000008 __far_veneer
90000000 g     O .text\t00000010 base_table
90000400 g     F .text\t00000010 far_fn
00000118 l       .itcm_text\t00000000 $t
"""


def make_checker(**kw):
    cfg = iso.Config(forbid=[iso.parse_range(FLASH_RANGE)], **kw)
    sections = {".itcm_text": iso.AddrRange(0x100, 0x12B)}
    c = iso.Checker(cfg, sections, iso.Symbols(SYMS))
    c.checked = [sections[".itcm_text"]]
    return c


def test_parser_reports_every_kind():
    insns = iso.parse_disassembly(SAMPLE)
    assert insns[0].func == "crit" and insns[0].mnemonic == "mrs"
    offenders = make_checker().check(".itcm_text", insns, iso.parse_contents(CONTENTS))
    text = "\n".join(map(str, offenders))
    assert "crit+0x10 @ 0x00000110: movt r3, #36865: movw/movt constant 0x90014566" in text
    assert "crit+0x14 @ 0x00000114: bx r3: register-indirect" in text
    assert "data word -> 0x90000000 <base_table>" in text
    assert "veneer jump to 0x90000400 <far_fn>" in text
    # The ITCM literal at 0x120 (loaded by ldr) points back into ITCM: fine.
    assert "0x00000118" not in text
    assert "bx lr" not in text and "pop" not in text and "b.w" not in text
    assert len(offenders) == 4


def test_allow_options_suppress_offenders():
    insns = iso.parse_disassembly(SAMPLE)
    data = iso.parse_contents(CONTENTS)
    c = make_checker(allow_register_branches=True,
                     allow_literals=[iso.parse_range("0x90000000+0x100000")],
                     allow_symbols={"far_fn"})
    assert c.check(".itcm_text", insns, data) == []


def test_parse_range_forms():
    assert iso.parse_range("0x90000000-0x9FFFFFFF") == iso.AddrRange(0x90000000, 0x9FFFFFFF)
    assert iso.parse_range("0x90000000+0x10000000") == iso.AddrRange(0x90000000, 0x9FFFFFFF)
    assert iso.parse_range("0x10") == iso.AddrRange(0x10, 0x10)


def test_external_veneer_is_followed():
    caller = """
00000100 <itcm_fn>:
 100:\tf000 f87e \tbl\t200 <__far_veneer>
"""
    veneer = """
00000200 <__far_veneer>:
 200:\tf240 4c01 \tmovw\tip, #1025\t@ 0x401
 204:\tf2c9 0c00 \tmovt\tip, #36864\t@ 0x9000
 208:\t4760      \tbx\tip
"""
    syms = SYMS + "00000200 l     F .text\t0000000c __far_veneer\n00000100 g     F .itcm_text\t00000004 itcm_fn\n"
    cfg = iso.Config(forbid=[iso.parse_range(FLASH_RANGE)])
    sections = {".itcm_text": iso.AddrRange(0x100, 0x103)}
    c = iso.Checker(cfg, sections, iso.Symbols(syms),
                    follow=lambda addr: (iso.parse_disassembly(veneer), {}))
    c.checked = [sections[".itcm_text"]]
    offenders = c.check(".itcm_text", iso.parse_disassembly(caller), {})
    assert len(offenders) == 1
    assert "call through veneer __far_veneer to 0x90000400 <far_fn>" in str(offenders[0])


# ------------------------------------------------------- returns vs. indirect

def _one(line: str) -> "iso.Insn":
    insns = iso.parse_disassembly("00000100 <fn>:\n" + line + "\n")
    assert len(insns) == 1, line
    return insns[0]


# arm-none-eabi-objdump -d lines (binutils 2.44 prints the T4 pop {pc}
# encoding f85d fb04 as "ldr.w pc, [sp], #4"; other versions drop the .w).
RETURN_LINES = [
    " 100:\tf85d fb04 \tldr.w\tpc, [sp], #4",
    " 100:\tf85d fb04 \tldr\tpc, [sp], #4",
    " 100:\tf85d fb04 \tLDR.W\tPC, [SP], #4",
    " 100:\tf85d fb04 \tldr.w\tpc,[sp],#0x4",
    " 100:\tf85d fb04 \tldrne.w\tpc, [sp], #4",
    " 100:\t4770      \tbx\tlr",
    " 100:\tbd00      \tpop\t{pc}",
    " 100:\tbd10      \tpop\t{r4, pc}",
    " 100:\te8bd 8030 \tpop.w\t{r4, r5, pc}",
    " 100:\te8bd 8030 \tldmia.w\tsp!, {r4, r5, pc}",
    " 100:\te8bd 8030 \tldmfd\tsp!, {r4, r5, pc}",
]

INDIRECT_LINES = [
    " 100:\tf85d fb08 \tldr.w\tpc, [sp], #8",
    " 100:\tf8dd f004 \tldr.w\tpc, [sp, #4]",
    " 100:\tf85d ff04 \tldr.w\tpc, [sp, #4]!",
    " 100:\tf85d fd04 \tldr.w\tpc, [sp, #-4]!",
    " 100:\tf8dd f000 \tldr.w\tpc, [sp]",
    " 100:\tf850 fb04 \tldr.w\tpc, [r0], #4",
    " 100:\tf8d0 f000 \tldr.w\tpc, [r0]",
    " 100:\tf850 f021 \tldr.w\tpc, [r0, r1, lsl #2]",
    " 100:\te89d 8010 \tldmia.w\tsp, {r4, pc}",
    " 100:\te890 8010 \tldmia.w\tr0, {r4, pc}",
    " 100:\te8b0 8010 \tldmia.w\tr0!, {r4, pc}",
    " 100:\te93d 8010 \tldmdb\tsp!, {r4, pc}",
    " 100:\te910 8010 \tldmdb\tr0, {r4, pc}",
    " 100:\t4718      \tbx\tr3",
    " 100:\t46bf      \tmov\tpc, r7",
]


@pytest.mark.parametrize("line", RETURN_LINES)
def test_returns_are_not_flagged(line):
    insn = _one(line)
    assert iso.is_return(insn), line
    assert not iso.is_register_branch(insn), line
    assert make_checker().check(".itcm_text", [insn], {}) == []


@pytest.mark.parametrize("line", INDIRECT_LINES)
def test_near_miss_pc_loads_are_flagged(line):
    insn = _one(line)
    assert not iso.is_return(insn), line
    assert iso.is_register_branch(insn), line
    offenders = make_checker().check(".itcm_text", [insn], {})
    assert len(offenders) == 1 and "register-indirect" in offenders[0].reason
    assert make_checker(allow_register_branches=True).check(".itcm_text", [insn], {}) == []


def test_loads_without_pc_are_not_branches():
    for line in (" 100:\tbd10      \tpop\t{r4}",
                 " 100:\tf85d 4b04 \tldr.w\tr4, [sp], #4",
                 " 100:\te8b0 0030 \tldmia.w\tr0!, {r4, r5}"):
        insn = _one(line)
        assert not iso.is_return(insn) and not iso.is_register_branch(insn), line


def test_pc_literal_load_is_not_a_return():
    # ldr.w pc, [pc, #n] is checked through its literal, never treated as a return.
    insn = _one(" 100:\tf8df f004 \tldr.w\tpc, [pc, #4]\t@ 108 <fn+0x8>")
    assert not iso.is_return(insn) and not iso.is_register_branch(insn)
    offenders = make_checker().check(".itcm_text", [insn], {0x108: 0x01, 0x109: 0x04, 0x10a: 0x00, 0x10b: 0x90})
    assert len(offenders) == 1 and "long jump to 0x90000400 <far_fn>" in str(offenders[0])


@needs_toolchain
def test_single_register_pop_return_in_elf(tmp_path):
    # GCC emits "ldr.w pc, [sp], #4" (pop {pc}) for frames that save only LR.
    AS = shutil.which("arm-none-eabi-as")
    if AS is None:
        pytest.skip("needs arm-none-eabi-as")
    src = tmp_path / "r.s"
    src.write_text("""
.syntax unified
.thumb
.cpu cortex-m7
.section .itcm_text,"ax",%progbits
.global ret_fn
.type ret_fn, %function
.thumb_func
ret_fn:
  str lr, [sp, #-4]!
  bl ret_leaf
  ldr pc, [sp], #4
.type ret_leaf, %function
.thumb_func
ret_leaf:
  bx lr
.global bad_fn
.type bad_fn, %function
.thumb_func
bad_fn:
  ldr pc, [sp], #8
.global _start
.text
.thumb_func
_start:
  b _start
""")
    obj = tmp_path / "r.o"
    subprocess.run([AS, str(src), "-o", str(obj)], check=True, capture_output=True, text=True)
    ld = tmp_path / "t.ld"
    ld.write_text(LINKER.format(flash="0x90000000"))
    elf = tmp_path / "r.elf"
    subprocess.run([GCC, "-nostdlib", "-nostartfiles", "-Wl,--no-warn-rwx-segments", "-T", str(ld),
                    str(obj), "-o", str(elf)], check=True, capture_output=True, text=True)
    dis = subprocess.run([OBJDUMP, "-d", "-j", ".itcm_text", str(elf)],
                         capture_output=True, text=True, check=True).stdout
    assert "pc, [sp], #4" in dis
    r = check(elf, "-j", ".itcm_text", "--forbid", FLASH_RANGE)
    assert r.returncode == 1
    assert "bad_fn" in r.stderr and "register-indirect" in r.stderr
    assert "ret_fn" not in r.stderr, r.stderr
