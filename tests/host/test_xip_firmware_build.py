"""Cross-compile the XIP application pieces for Cortex-M7 and prove isolation.

Links update_lib/src/xip_flash_writer.c, the Cortex-M hooks, system_xip.c and
the HyperBus binding (against a header with H7-Prototype's hb_flash_*
interface) into small ELFs, then runs tools/check_section_isolation.py over
.itcm_text, directly and through cmake/launchcore_xip.cmake. Skips cleanly
without arm-none-eabi-gcc.
"""
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools/check_section_isolation.py"
GCC = shutil.which("arm-none-eabi-gcc")
OBJDUMP = shutil.which("arm-none-eabi-objdump")
pytestmark = pytest.mark.skipif(GCC is None or OBJDUMP is None,
                                reason="needs arm-none-eabi-gcc and arm-none-eabi-objdump")

CFLAGS = ["-mcpu=cortex-m7", "-mthumb", "-DLAUNCHCORE_BOOTLOADER_COPIES=0", "-mfpu=fpv5-d16", "-mfloat-abi=hard", "-std=c11",
          "-Wall", "-Wextra", "-Werror", "-ffunction-sections", "-fdata-sections",
          "-fno-builtin", "-fno-tree-loop-distribute-patterns",
          f"-I{ROOT / 'update_lib/include'}", f"-I{ROOT / 'bootloader/include'}"]

LINKER = """
ENTRY(_start)
MEMORY {
  ITCM (rwx)  : ORIGIN = 0x00000000, LENGTH = 64K
  DTCM (rw)   : ORIGIN = 0x20000000, LENGTH = 128K
  FLASH (rx)  : ORIGIN = 0x90000400, LENGTH = 1M
}
SECTIONS {
  .isr_vector : { . = ALIGN(1024); __Vectors = .; KEEP(*(.isr_vector)) . = ALIGN(4); } > FLASH
  .text : { *(.text*) *(.rodata*) } > FLASH
  .ARM.exidx : { *(.ARM.exidx*) } > FLASH
  .itcm_text : { . = ALIGN(8); __itcm_start = .; . = . + 0x100; *(.itcm_text) *(.itcm_text*) . = ALIGN(8); __itcm_end = .; } > ITCM AT> FLASH
  __itcm_load = LOADADDR(.itcm_text);
  .data : { *(.data*) } > DTCM AT> FLASH
  .bss : { *(.bss*) *(COMMON) } > DTCM
  %EXTRA%
}
"""
EXTRA_REGIONS = """
  .dtcm_bss (NOLOAD) : { . = ALIGN(8); __dtcm_bss_start = .; *(.dtcm_bss*) . = ALIGN(8); __dtcm_bss_end = .; } > DTCM
  .dma_buffer (NOLOAD) : { . = ALIGN(32); __dma_buffer_start = .; *(.dma_buffer*) . = ALIGN(32); __dma_buffer_end = .; } > DTCM
  .ext_bss (NOLOAD) : { . = ALIGN(32); __ext_bss_start = .; *(.ext_bss*) . = ALIGN(32); __ext_bss_end = .; } > DTCM
"""

# Device hooks standing in for a real driver: RAM-resident, register-like.
FAKE_DEVICE = r"""
#include "launchcore/xip_flash_writer.h"
static volatile uint32_t *const reg = (volatile uint32_t *)0x52005000u;
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_enter_mmap(void) { reg[0] = 3u; }
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_exit_mmap(void) { reg[0] = 0u; }
LAUNCHCORE_XIP_FASTCODE uint16_t launchcore_xip_dev_read_status(void) { return (uint16_t)reg[1]; }
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_clear_status(void) { reg[2] = 0x71u; }
LAUNCHCORE_XIP_FASTCODE launchcore_xip_status_t launchcore_xip_dev_wait_ready(uint32_t t, uint16_t *s)
{ while ((reg[1] & LAUNCHCORE_XIP_SR_DRB) == 0u && t-- != 1u) {} *s = (uint16_t)reg[1]; return LAUNCHCORE_XIP_OK; }
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_erase_start(uint32_t o) { reg[3] = o; }
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_erase_suspend(void) { reg[2] = 0xB0u; }
LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_erase_resume(void) { reg[2] = 0x30u; }
LAUNCHCORE_XIP_FASTCODE launchcore_xip_status_t launchcore_xip_dev_program_page(uint32_t o, const uint8_t *d, uint32_t n)
{ for (uint32_t i = 0; i < n; i += 2u) reg[4] = o + d[i]; return LAUNCHCORE_XIP_OK; }
"""

MAIN = r"""
#include "launchcore/xip_flash_writer.h"
uint32_t SystemCoreClock = 550000000u;
__attribute__((section(".isr_vector"), used)) const uint32_t vectors[2] = {0x20020000u, 0x90000801u};
static const launchcore_xip_writer_config_t cfg = {
    .flash_base = 0x90000000u, .flash_size = 0x04000000u, .sector_bytes = 0x40000u,
    .page_bytes = 512u, .ecc_unit_bytes = 16u };
void SystemInit(void);
int main(void)
{
    uint8_t b[40] = {1};
    if (!launchcore_xip_writer_init(&cfg)) return 1;
    const launchcore_storage_driver_t *d = &launchcore_xip_flash_storage_driver;
    if (d->erase(0x90040000u, 0x40000u) != LAUNCHCORE_STORAGE_OK) return 2;
    return d->write(0x90040000u, b, sizeof(b)) == LAUNCHCORE_STORAGE_OK ? 0 : 3;
}
void _start(void) { SystemInit(); (void)main(); for (;;) {} }
"""

# Mirrors the H7-Prototype Bootloader/hyperbus.h interface the binding targets.
HYPERBUS_H = r"""
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifndef HB_FASTCODE
#define HB_FASTCODE
#endif
#define HB_SR_DRB   (1u << 7)
#define HB_SR_ESSB  (1u << 6)
#define HB_SR_ESB   (1u << 5)
#define HB_SR_PSB   (1u << 4)
#define HB_SR_WBASB (1u << 3)
#define HB_SR_PSSB  (1u << 2)
#define HB_SR_SLSB  (1u << 1)
typedef enum { HB_OK = 0, HB_ERR_TIMEOUT, HB_ERR_PROGRAM, HB_ERR_ERASE, HB_ERR_LOCKED, HB_ERR_ARG,
               HB_ERR_PROBE, HB_ERR_VERIFY, HB_BUSY } hb_status_t;
HB_FASTCODE void hb_flash_enter_mmap(void);
HB_FASTCODE void hb_flash_exit_mmap(void);
HB_FASTCODE uint16_t hb_flash_read_status(void);
HB_FASTCODE void hb_flash_clear_status(void);
HB_FASTCODE hb_status_t hb_flash_wait_ready(uint32_t timeout_cycles, uint16_t *status_out);
HB_FASTCODE void hb_flash_erase_start(uint32_t byte_offset);
HB_FASTCODE void hb_flash_erase_suspend(void);
HB_FASTCODE void hb_flash_erase_resume(void);
HB_FASTCODE hb_status_t hb_flash_program_page(uint32_t byte_offset, const uint8_t *data, uint32_t len);
"""

HYPERBUS_C = r"""
#include "hyperbus.h"
static volatile uint32_t *const reg = (volatile uint32_t *)0x52005000u;
HB_FASTCODE void hb_flash_enter_mmap(void) { reg[0] = 3u; }
HB_FASTCODE void hb_flash_exit_mmap(void) { reg[0] = 0u; }
HB_FASTCODE uint16_t hb_flash_read_status(void) { return (uint16_t)reg[1]; }
HB_FASTCODE void hb_flash_clear_status(void) { reg[2] = 0x71u; }
HB_FASTCODE hb_status_t hb_flash_wait_ready(uint32_t t, uint16_t *s) { (void)t; *s = (uint16_t)reg[1]; return HB_OK; }
HB_FASTCODE void hb_flash_erase_start(uint32_t o) { reg[3] = o; }
HB_FASTCODE void hb_flash_erase_suspend(void) { reg[2] = 0xB0u; }
HB_FASTCODE void hb_flash_erase_resume(void) { reg[2] = 0x30u; }
HB_FASTCODE hb_status_t hb_flash_program_page(uint32_t o, const uint8_t *d, uint32_t n)
{ for (uint32_t i = 0; i < n; i += 2u) reg[4] = o + d[i]; return HB_OK; }
"""

FASTCODE_DEF = '-DHB_FASTCODE=__attribute__((section(".itcm_text"),noinline))'
LOCAL_HEADER_DEF = '-DLAUNCHCORE_XIP_HYPERBUS_HEADER="hyperbus.h"'

# Register-like hb_port_* hooks for LaunchCore's own HyperBus driver
# (bootloader/drivers/hyperbus/hyperbus_flash.c): the hooks the driver reaches
# from HB_FASTCODE code are HB_FASTCODE too, as in hyperbus_stm32h7.c.
FAKE_PORT = r"""
#include "launchcore/drivers/hyperbus.h"
static volatile uint32_t *const r = (volatile uint32_t *)0x52005000u;
HB_FASTCODE void hb_port_flash_write(uint32_t a, const uint8_t *d, uint32_t n) { r[0] = a; while (n--) r[1] = *d++; }
HB_FASTCODE void hb_port_flash_read(uint32_t a, uint8_t *d, uint32_t n) { r[0] = a; while (n--) *d++ = (uint8_t)r[1]; }
uint32_t hb_port_flash_set_latency(uint8_t tacc, uint8_t trwr, bool v) { return ((uint32_t)trwr << 16) | ((uint32_t)tacc << 8) | (v ? 0u : 1u); }
HB_FASTCODE void hb_port_flash_enter_mmap(void) { r[2] = 3u; }
HB_FASTCODE void hb_port_flash_exit_mmap(void) { r[2] = 0u; }
HB_FASTCODE bool hb_port_flash_is_mmap(void) { return r[2] == 3u; }
void hb_port_flash_mapped_read(uint32_t o, void *d, uint32_t n) { (void)o; (void)d; (void)n; }
HB_FASTCODE uint32_t hb_port_cycles(void) { return r[3]; }
HB_FASTCODE uint32_t hb_port_cycles_per_us(void) { return 550u; }
void hb_port_cycle_counter_init(void) {}
"""


def link(tmp_path: Path, sources, opt="-O2", extra_regions=True, defines=()):
    ld = tmp_path / "app.ld"
    ld.write_text(LINKER.replace("%EXTRA%", EXTRA_REGIONS if extra_regions else ""))
    elf = tmp_path / f"app{opt}.elf"
    subprocess.run([GCC, *CFLAGS, opt, *defines, f"-I{tmp_path}", "-nostartfiles", "-T", str(ld),
                    "-Wl,--gc-sections,--no-warn-rwx-segments", *map(str, sources), "-o", str(elf), "-lc"],
                   check=True, capture_output=True, text=True)
    return elf


def isolation(elf: Path, *extra: str):
    return subprocess.run([sys.executable, str(TOOL), str(elf), "--objdump", OBJDUMP,
                           "-j", ".itcm_text", "--forbid", "0x90000000-0x9FFFFFFF", *extra],
                          capture_output=True, text=True)


def write(tmp_path: Path, name: str, text: str) -> Path:
    p = tmp_path / name
    p.write_text(text)
    return p


@pytest.mark.parametrize("opt", ["-O2", "-Os", "-O0"])
def test_writer_itcm_code_is_isolated(tmp_path, opt):
    src = ROOT / "update_lib/src"
    elf = link(tmp_path, [write(tmp_path, "main.c", MAIN), write(tmp_path, "dev.c", FAKE_DEVICE),
                          src / "xip_flash_writer.c", src / "xip_flash_writer_cortexm.c",
                          src / "system_xip.c"], opt)
    r = isolation(elf, "--require-symbol", "erase_slice", "--require-symbol", "itcm_program",
                  "--require-symbol", "itcm_erase_first", "--require-symbol", "itcm_erase_resume",
                  "--require-symbol", "launchcore_xip_crit_enter", "--require-symbol", "launchcore_xip_cycles")
    assert r.returncode == 0, r.stderr
    # Nothing from the flash-side API leaked into ITCM.
    itcm = subprocess.run([OBJDUMP, "-d", "-j", ".itcm_text", str(elf)], capture_output=True,
                          text=True, check=True).stdout
    for flash_side in ("launchcore_xip_flash_program>", "drv_write>", "memcpy>", "memset>"):
        assert flash_side not in itcm


def test_hyperbus_binding_is_isolated(tmp_path):
    src = ROOT / "update_lib/src"
    write(tmp_path, "hyperbus.h", HYPERBUS_H)
    elf = link(tmp_path, [write(tmp_path, "main.c", MAIN), write(tmp_path, "hyperbus.c", HYPERBUS_C),
                          src / "xip_flash_writer.c", src / "xip_flash_writer_cortexm.c",
                          src / "xip_flash_hyperbus.c", src / "system_xip.c"],
               defines=(FASTCODE_DEF, LOCAL_HEADER_DEF))
    r = isolation(elf, "--require-symbol", "hb_flash_program_page",
                  "--require-symbol", "launchcore_xip_dev_program_page")
    assert r.returncode == 0, r.stderr


def test_launchcore_hyperbus_driver_binding_is_isolated(tmp_path):
    """The writer bound to LaunchCore's upstreamed HyperBus driver (default
    header) keeps every .itcm_text path inside ITCM."""
    src = ROOT / "update_lib/src"
    elf = link(tmp_path, [write(tmp_path, "main.c", MAIN), write(tmp_path, "port.c", FAKE_PORT),
                          ROOT / "bootloader/drivers/hyperbus/hyperbus_flash.c",
                          src / "xip_flash_writer.c", src / "xip_flash_writer_cortexm.c",
                          src / "xip_flash_hyperbus.c", src / "system_xip.c"],
               defines=(FASTCODE_DEF,))
    r = isolation(elf, "--require-symbol", "hb_flash_program_page",
                  "--require-symbol", "hb_flash_erase_start",
                  "--require-symbol", "launchcore_xip_dev_program_page")
    assert r.returncode == 0, r.stderr


def test_hyperbus_binding_rejects_mismatched_status(tmp_path):
    write(tmp_path, "hyperbus.h", HYPERBUS_H.replace("HB_ERR_VERIFY, HB_BUSY", "HB_BUSY, HB_ERR_VERIFY"))
    r = subprocess.run([GCC, *CFLAGS, LOCAL_HEADER_DEF, f"-I{tmp_path}", "-c",
                        str(ROOT / "update_lib/src/xip_flash_hyperbus.c"),
                        "-o", str(tmp_path / "x.o")], capture_output=True, text=True)
    assert r.returncode != 0 and "must match" in r.stderr


def test_system_xip_links_without_optional_regions(tmp_path):
    src = ROOT / "update_lib/src"
    for extra in (True, False):
        elf = link(tmp_path, [write(tmp_path, "main.c", MAIN), write(tmp_path, "dev.c", FAKE_DEVICE),
                              src / "xip_flash_writer.c", src / "xip_flash_writer_cortexm.c",
                              src / "system_xip.c"], extra_regions=extra)
        dis = subprocess.run([OBJDUMP, "-d", str(elf)], capture_output=True, text=True, check=True).stdout
        body = dis[dis.index("<SystemInit>:"):]
        body = body[:body.index("\n\n")]
        assert "0xe000e" in body  # SCB (VTOR/CPACR) base
        assert ".word\t0x90000400" in body  # VTOR <- __Vectors


def test_cmake_helpers_build_and_gate(tmp_path):
    if shutil.which("cmake") is None:
        pytest.skip("needs cmake")
    proj = tmp_path / "proj"
    proj.mkdir()
    write(proj, "main.c", MAIN)
    write(proj, "dev.c", FAKE_DEVICE)
    write(proj, "app.ld", LINKER.replace("%EXTRA%", EXTRA_REGIONS))
    write(proj, "bad.c", '#include "launchcore/xip_flash_writer.h"\n'
                         "__attribute__((noinline)) int flash_side(int x) { return x * 3; }\n"
                         "LAUNCHCORE_XIP_FASTCODE int itcm_bad(int x) { return flash_side(x) + 1; }\n")
    cmake_lists = f"""cmake_minimum_required(VERSION 3.20)
project(xip_app C)
include("{ROOT / 'cmake/launchcore_xip.cmake'}")
foreach(name good bad)
  add_executable(${{name}}.elf main.c dev.c)
  launchcore_add_xip_flash_writer(${{name}}.elf CORTEXM)
  launchcore_add_system_xip(${{name}}.elf)
  target_compile_definitions(${{name}}.elf PRIVATE LAUNCHCORE_BOOTLOADER_COPIES=0)
  target_compile_options(${{name}}.elf PRIVATE -mcpu=cortex-m7 -mthumb -mfpu=fpv5-d16 -mfloat-abi=hard -O2)
  target_link_options(${{name}}.elf PRIVATE -mcpu=cortex-m7 -mthumb -mfpu=fpv5-d16 -mfloat-abi=hard
    -nostartfiles -T${{CMAKE_SOURCE_DIR}}/app.ld -Wl,--no-warn-rwx-segments)
  launchcore_check_section_isolation(${{name}}.elf SECTIONS .itcm_text FORBID 0x90000000-0x9FFFFFFF
    REQUIRE_SYMBOLS erase_slice)
endforeach()
target_sources(bad.elf PRIVATE bad.c)
target_link_options(bad.elf PRIVATE -Wl,--undefined=itcm_bad)
"""
    write(proj, "CMakeLists.txt", cmake_lists)
    build = tmp_path / "build"
    subprocess.run(["cmake", "-S", str(proj), "-B", str(build),
                    f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/arm-none-eabi.cmake'}",
                    f"-DCMAKE_OBJDUMP={OBJDUMP}"], check=True, capture_output=True, text=True)
    good = subprocess.run(["cmake", "--build", str(build), "--target", "good.elf"],
                          capture_output=True, text=True)
    assert good.returncode == 0, good.stdout + good.stderr
    bad = subprocess.run(["cmake", "--build", str(build), "--target", "bad.elf"],
                         capture_output=True, text=True)
    assert bad.returncode != 0
    assert "called from itcm_bad" in bad.stdout + bad.stderr
