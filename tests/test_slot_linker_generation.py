#!/usr/bin/env python3
"""Per-slot, multi-region linker generation (launchcore_generate_slot_linker_scripts).

Generates the H7-Prototype layout (XIP slots at 0x90040000/0x91040000, 0x400
header, ITCM/DTCM/AXI/SRAM1-2/HyperRAM) and, when arm-none-eabi-gcc is on
PATH, links a minimal Cortex-M7 application for each slot and checks where
the vector table, entry point and sections land.
"""
from __future__ import annotations

import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).parents[1]).resolve()
GCC = shutil.which("arm-none-eabi-gcc")
READELF = shutil.which("arm-none-eabi-readelf")
NM = shutil.which("arm-none-eabi-nm")
OBJCOPY = shutil.which("arm-none-eabi-objcopy")
HAVE_ARM = all((GCC, READELF, NM, OBJCOPY))

H7_BOARD_CONFIG = """#pragma once
#define LAUNCHCORE_INTERNAL_FLASH_BASE 0x08000000u
#define LAUNCHCORE_INTERNAL_FLASH_SIZE 0x00100000u
#define LAUNCHCORE_INTERNAL_SRAM_BASE 0x24000000u
#define LAUNCHCORE_INTERNAL_SRAM_SIZE 0x00050000u
#define LAUNCHCORE_BOOTLOADER_SIZE 0x00020000u
#define BOARD_SLOT_A_BASE 0x90040000u
#define BOARD_SLOT_A_SIZE 0x01000000u
#define BOARD_SLOT_B_BASE 0x91040000u
#define BOARD_SLOT_B_SIZE 0x01000000u
#define BOARD_IMAGE_HEADER_BYTES 0x00000400u
#define BOARD_VECTOR_TABLE 0x90040400u
#define BOARD_SLOT_B_VECTOR_TABLE {slot_b_vector}
"""

H7_ARGS = """
  CPU cortex-m7
  REGIONS "ITCM:rwx:0x00000000:64K" "DTCM:rw:0x20000000:128K" "AXI:rw:0x24000000:320K"
          "SRAM12:rw:0x30000000:32K" "HYPERRAM:rw:0x70000000:64M"
  DATA_REGION AXI STACK_REGION DTCM
  ITCM_REGION ITCM ITCM_RESERVE 0x100 DTCM_REGION DTCM
  DMA_REGION SRAM12 EXT_RAM_REGION HYPERRAM
  BOOT_INFO_REGION DTCM
  HEAP_SIZE 0 STACK_SIZE 0x4000
"""

APP_SOURCE = r"""
#include <stdint.h>
extern uint32_t _estack;
extern uint8_t __launchcore_boot_info_start[];
extern uint8_t __dma_buffer_start[], __ext_bss_start[]; /* H7-Prototype names */
void Reset_Handler(void);
void Default_Handler(void) { for (;;) {} }
/* 16 system + 150 STM32H735 interrupt vectors: 664 bytes, so VTOR needs 1 KiB alignment. */
__attribute__((section(".isr_vector"), used))
const void *const g_vectors[166] = { &_estack, (void *)Reset_Handler,
    [2 ... 165] = (void *)Default_Handler };
__attribute__((section(".itcm_text"), noinline)) uint32_t itcm_fn(uint32_t x) { return x * 3u; }
__attribute__((section(".dtcm_bss"))) uint32_t g_dtcm_bss[4];
__attribute__((section(".dtcm_data"))) uint32_t g_dtcm_data = 7u;
__attribute__((section(".dma_nocache"))) uint8_t g_dma[64];
__attribute__((section(".ext_ram"))) uint8_t g_ext[256];
uint32_t g_data = 5u;
uint32_t g_bss;
void Reset_Handler(void)
{
    g_bss = itcm_fn(g_data) + g_dtcm_data + g_dtcm_bss[0] + g_dma[0] + g_ext[0] +
            __launchcore_boot_info_start[0] + __dma_buffer_start[1] + __ext_bss_start[1];
    for (;;) {}
}
"""

# Like a CubeMX project: the handler, the HAL and a static callback, all unmarked.
VENDOR_SOURCE = r"""
volatile int g_done;
__attribute__((noinline)) int vendor_other(int x) { return x + 1; }
__attribute__((noinline)) static void vendor_done(void) { g_done = vendor_other(g_done); }
void (*volatile g_callback)(void) = vendor_done;
void vendor_dma_irq(void) { g_callback(); }
void DMA1_Stream0_IRQHandler(void) { vendor_dma_irq(); }
"""

FAST_SOURCE = r"""
#include "launchcore/fast.h"
extern uint32_t _estack;
int helper_fast(int x);
int helper_flash(int x);
void Reset_Handler(void);
void DMA1_Stream0_IRQHandler(void);
void SystemInit(void);
__attribute__((section(".isr_vector"), used))
const void *const g_vectors[3] = { &_estack, (void *)Reset_Handler, (void *)DMA1_Stream0_IRQHandler };
LAUNCHCORE_FAST_CONST int k_table[4] = {1, 2, 3, 4};
LAUNCHCORE_FAST_DATA int g_gain = 3;
LAUNCHCORE_FAST_BSS int g_state;
LAUNCHCORE_FLASH_CONST int k_flash_table[2] = {8, 9};
LAUNCHCORE_FAST_INLINE int look_up(int x) { return k_table[x & 3]; }
LAUNCHCORE_FAST int fast_fn(int x) { g_state += helper_fast(look_up(x)) * g_gain; return g_state; }
LAUNCHCORE_FLASH_FAST int flash_fn(int x) { return helper_flash(k_flash_table[x & 1]); }
void Reset_Handler(void)
{
    SystemInit();
    if (launchcore_fast_flash_install(launchcore_storage_driver()) >= 0) g_state = flash_fn(fast_fn(1));
    for (;;) {}
}
const launchcore_storage_driver_t *launchcore_storage_driver(void) { return 0; }
"""

PLAIN_APP_SOURCE = r"""
#include <stdint.h>
extern uint32_t _estack;
void Reset_Handler(void);
__attribute__((section(".isr_vector"), used))
const void *const g_vectors[2] = { &_estack, (void *)Reset_Handler };
__attribute__((section(".dtcm_bss"))) uint32_t g_folded_bss;
uint32_t g_data = 5u;
#ifdef WANT_DMA
__attribute__((section(".dma_nocache"))) uint8_t g_dma[64];
#endif
void Reset_Handler(void)
{
    g_folded_bss = g_data;
#ifdef WANT_DMA
    g_dma[0] = 1u;
#endif
    for (;;) {}
}
"""


def output_text(result: subprocess.CompletedProcess) -> str:
    """stdout + stderr with CMake's message wrapping collapsed."""
    return " ".join((result.stdout + result.stderr).split())


def configure(root: Path, board_config: str, call: str) -> subprocess.CompletedProcess:
    (root / "board_config.h").write_text(board_config)
    (root / "CMakeLists.txt").write_text(
        "cmake_minimum_required(VERSION 3.20)\nproject(slot_linker_test NONE)\n"
        f"include(\"{(ROOT / 'cmake/launchcore_stm32.cmake').as_posix()}\")\n{call}\n"
    )
    return subprocess.run(["cmake", "-S", str(root), "-B", str(root / "build")],
                          capture_output=True, text=True)


def link(root: Path, script: Path, source: str, name: str, *defines: str) -> subprocess.CompletedProcess:
    (root / f"{name}.c").write_text(source)
    return subprocess.run(
        [GCC, "-mcpu=cortex-m7", "-mthumb", "-DLAUNCHCORE_BOOTLOADER_COPIES=0", "-Os", "-ffunction-sections", "-fdata-sections",
         "-nostdlib", "-nostartfiles", "-Wl,--gc-sections", "-Wl,--fatal-warnings",
         *[f"-D{d}" for d in defines], "-T", str(script),
         str(root / f"{name}.c"), "-o", str(root / f"{name}.elf")],
        capture_output=True, text=True)


def sections(elf: Path) -> dict[str, tuple[str, int, int]]:
    out = subprocess.run([READELF, "-SW", str(elf)], check=True, capture_output=True, text=True).stdout
    found = {}
    for line in out.splitlines():
        m = re.match(r"\s*\[\s*\d+\]\s+(\S+)\s+(\S+)\s+([0-9a-f]+)\s+[0-9a-f]+\s+([0-9a-f]+)", line)
        if m:
            found[m.group(1)] = (m.group(2), int(m.group(3), 16), int(m.group(4), 16))
    return found


def load_addresses(elf: Path) -> list[tuple[int, int, int]]:
    """(vaddr, paddr, filesz) of every PT_LOAD segment."""
    out = subprocess.run([READELF, "-lW", str(elf)], check=True, capture_output=True, text=True).stdout
    segments = []
    for line in out.splitlines():
        fields = line.split()
        if fields and fields[0] == "LOAD":
            segments.append((int(fields[2], 16), int(fields[3], 16), int(fields[4], 16)))
    return segments


def symbols(elf: Path) -> dict[str, int]:
    out = subprocess.run([NM, str(elf)], check=True, capture_output=True, text=True).stdout
    return {f[2]: int(f[0], 16) for f in (l.split() for l in out.splitlines()) if len(f) == 3}


def entry_point(elf: Path) -> int:
    out = subprocess.run([READELF, "-hW", str(elf)], check=True, capture_output=True, text=True).stdout
    return int(re.search(r"Entry point address:\s+0x([0-9a-f]+)", out).group(1), 16)


def mkimage(binary: Path, output: Path, slot_base: int, *extra: str,
            header: int = 0x400) -> subprocess.CompletedProcess:
    return subprocess.run(
        [sys.executable, str(ROOT / "tools/mkimage.py"), "--input", str(binary),
         "--output", str(output), "--cpu", "cortex-m7", "--slot-base", hex(slot_base),
         "--vector-table", hex(slot_base + header), "--header-size", hex(header),
         "--vector-alignment", "0x200", "--version", "1.0.0", "--xip", *extra],
        capture_output=True, text=True)


M33_BOARD_CONFIG = """
#define LAUNCHCORE_INTERNAL_SRAM_BASE 0x20000000u
#define LAUNCHCORE_INTERNAL_SRAM_SIZE 0x00040000u
#define APP_SLOT_A_BASE 0x08008000u
#define APP_SLOT_A_SIZE 0x00078000u
#define APP_SLOT_B_BASE 0x08080000u
#define APP_SLOT_B_SIZE 0x00078000u
"""


def m33_call(extra: str) -> str:
    return f"""
launchcore_generate_slot_linker_scripts(
  BSP_CONFIG "${{CMAKE_SOURCE_DIR}}/board_config.h" LAYOUT_PREFIX APP {extra}
  OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/generated" SLOTS A B
  OUT_APPLICATION_SCRIPTS APP_SCRIPTS OUT_HEADER_SIZE HEADER OUT_VECTOR_TABLES VECTORS)
message(STATUS "LC_RESULT header=${{HEADER}} vectors=${{VECTORS}}")
"""


class SlotLinkerGenerationTests(unittest.TestCase):
    def test_cortex_m33_defaults_to_a_0x400_header(self):
        # STM32H5/U5 tables have 142-149 entries: 0x400 without being asked.
        with tempfile.TemporaryDirectory() as directory:
            result = configure(Path(directory), M33_BOARD_CONFIG, m33_call("CPU cortex-m33"))
            self.assertEqual(result.returncode, 0, output_text(result))
            self.assertIn("LC_RESULT header=0x400 vectors=0x8008400;0x8080400", result.stdout)

    def test_cortex_m4_keeps_the_0x200_header(self):
        with tempfile.TemporaryDirectory() as directory:
            result = configure(Path(directory), M33_BOARD_CONFIG, m33_call("CPU cortex-m4"))
            self.assertEqual(result.returncode, 0, output_text(result))
            self.assertIn("LC_RESULT header=0x200 vectors=0x8008200;0x8080200", result.stdout)

    def test_vector_count_derives_header_and_alignment(self):
        cases = (("CPU cortex-m33 VECTOR_COUNT 125", "0x200"),   # e.g. an STM32L5
                 ("CPU cortex-m4 VECTOR_COUNT 149", "0x400"),
                 ("VECTOR_COUNT 300", "0x800"))
        for extra, header in cases:
            with self.subTest(extra=extra), tempfile.TemporaryDirectory() as directory:
                result = configure(Path(directory), M33_BOARD_CONFIG, m33_call(extra))
                self.assertEqual(result.returncode, 0, output_text(result))
                self.assertIn(f"LC_RESULT header={header} ", result.stdout)

    def test_vector_count_rejects_a_misaligned_layout(self):
        with tempfile.TemporaryDirectory() as directory:
            result = configure(Path(directory), M33_BOARD_CONFIG + "#define APP_VECTOR_TABLE 0x08008200u\n",
                               m33_call("VECTOR_COUNT 142"))
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("not aligned to 0x400", output_text(result))
        with tempfile.TemporaryDirectory() as directory:
            result = configure(Path(directory), M33_BOARD_CONFIG + "#define APP_VECTOR_TABLE 0x08008200u\n",
                               m33_call("CPU cortex-m33"))
            self.assertNotEqual(result.returncode, 0)

    def test_single_script_generator_takes_vector_count(self):
        board_config = """
#define LAUNCHCORE_INTERNAL_FLASH_BASE 0x08000000u
#define LAUNCHCORE_INTERNAL_FLASH_SIZE 0x00200000u
#define LAUNCHCORE_INTERNAL_SRAM_BASE 0x20000000u
#define LAUNCHCORE_INTERNAL_SRAM_SIZE 0x00040000u
#define LAUNCHCORE_BOOTLOADER_SIZE 0x00008000u
#define TEST_SLOT_A_BASE 0x08008000u
#define TEST_SLOT_A_SIZE 0x00078000u
#define TEST_VECTOR_TABLE 0x08008200u
"""
        for extra, ok in (("VECTOR_COUNT 118", True), ("VECTOR_COUNT 149", False),
                          ("CPU cortex-m33", False), ("CPU cortex-m4", True)):
            with self.subTest(extra=extra), tempfile.TemporaryDirectory() as directory:
                result = configure(Path(directory), board_config, f"""
launchcore_generate_linker_scripts(BSP_CONFIG "${{CMAKE_SOURCE_DIR}}/board_config.h"
  LAYOUT_PREFIX TEST OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/generated" {extra}
  OUT_BOOTLOADER_SCRIPT BOOT_SCRIPT OUT_APPLICATION_SCRIPT APP_SCRIPT)
""")
                self.assertEqual(result.returncode == 0, ok, output_text(result))

    def generate_h7(self, root: Path, slot_b_vector: str = "0x91040400u") -> subprocess.CompletedProcess:
        return configure(root, H7_BOARD_CONFIG.format(slot_b_vector=slot_b_vector), f"""
launchcore_generate_slot_linker_scripts(
  BSP_CONFIG "${{CMAKE_SOURCE_DIR}}/board_config.h" LAYOUT_PREFIX BOARD
  OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/generated" SLOTS A B {H7_ARGS}
  OUT_APPLICATION_SCRIPTS APP_SCRIPTS OUT_BOOTLOADER_SCRIPT BOOT_SCRIPT
  OUT_HEADER_SIZE HEADER OUT_VECTOR_TABLES VECTORS)
message(STATUS "LC_RESULT header=${{HEADER}} vectors=${{VECTORS}} a=${{APP_SCRIPTS_A}}")
""")

    def test_h7_layout_generates_one_script_per_slot(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            result = self.generate_h7(root)
            self.assertEqual(result.returncode, 0, output_text(result))
            self.assertIn("LC_RESULT header=0x400 vectors=0x90040400;0x91040400", result.stdout)
            self.assertIn("launchcore_application_slotA.ld", result.stdout)
            generated = root / "build/generated"
            for slot, vector in (("A", "0x90040400"), ("B", "0x91040400")):
                script = (generated / f"launchcore_application_slot{slot}.ld").read_text()
                self.assertIn(f"FIRMWARE_FLASH (rx) : ORIGIN = {vector}, LENGTH = 0xfffc00", script)
                # The boot-info block is carved out of the start of DTCM.
                self.assertIn("DTCM (rw) : ORIGIN = 0x20000080, LENGTH = 0x1ff80", script)
                self.assertIn("LAUNCHCORE_BOOT_INFO (rw) : ORIGIN = 0x20000000, LENGTH = 0x80", script)
                self.assertIn("_estack = ORIGIN(DTCM) + LENGTH(DTCM);", script)
                self.assertIn("ORIGIN(FIRMWARE_FLASH) % 0x400 == 0", script)
                self.assertNotIn("@LC_", script)
            boot = (generated / "launchcore_bootloader.ld").read_text()
            # DTCM is not the bootloader's SRAM, so its RAM region is untouched.
            self.assertIn("BOOTLOADER_RAM   (rwx) : ORIGIN = 0x24000000, LENGTH = 0x50000", boot)

    @unittest.skipUnless(HAVE_ARM, "arm-none-eabi toolchain not on PATH")
    def test_fast_functions(self):
        include = [f"-I{ROOT / 'update_lib/include'}", f"-I{ROOT / 'bootloader/include'}"]
        with_flash = H7_ARGS.replace('"HYPERRAM:rw:0x70000000:64M"',
                                     '"HYPERRAM:rw:0x70000000:64M" "IFLASH:rx:0x080E0000:128K"') + (
            '  FLASH_CODE_REGION IFLASH FAST_OBJECTS "*fast_helper.o" FLASH_OBJECTS "*flash_helper.o"\n'
            '  FAST_FUNCTIONS DMA1_Stream0_IRQHandler vendor_dma_irq vendor_done\n')
        plain = 'REGIONS "AXI:rw:0x24000000:320K" CPU cortex-m7'
        for name, args in (("regions", with_flash), ("plain", plain)):
            with self.subTest(name), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                result = configure(root, H7_BOARD_CONFIG.format(slot_b_vector="0x91040400u"), f"""
launchcore_generate_slot_linker_scripts(
  BSP_CONFIG "${{CMAKE_SOURCE_DIR}}/board_config.h" LAYOUT_PREFIX BOARD
  OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/generated" SLOTS A B {args}
  OUT_APPLICATION_SCRIPTS APP_SCRIPTS)
""")
                self.assertEqual(result.returncode, 0, output_text(result))
                sources = {"fast_app": FAST_SOURCE,
                           "fast_helper": "int helper_fast(int x) { return x * 5; }\n",
                           "flash_helper": "int helper_flash(int x) { return x * 7; }\n",
                           "vendor": VENDOR_SOURCE}
                for stem, text in sources.items():
                    (root / f"{stem}.c").write_text(text)
                    subprocess.run([GCC, "-mcpu=cortex-m7", "-mthumb", "-DLAUNCHCORE_BOOTLOADER_COPIES=0", "-Os", "-Wall", "-Wextra", "-Werror",
                                    "-ffunction-sections", "-fdata-sections", "-funwind-tables", *include, "-c",
                                    str(root / f"{stem}.c"), "-o", str(root / f"{stem}.o")], check=True)
                system = [str(ROOT / "update_lib/src/system_xip.c"), str(ROOT / "update_lib/src/fast_flash.c")]
                elf = root / "fast.elf"
                linked = subprocess.run(
                    [GCC, "-mcpu=cortex-m7", "-mthumb", "-DLAUNCHCORE_BOOTLOADER_COPIES=0", "-O3", "-Wall", "-Wextra", "-Werror", *include,
                     "-ffunction-sections", "-nostartfiles", "--specs=nosys.specs", "-Wl,--gc-sections",
                     "-T", str(root / "build/generated/launchcore_application_slotB.ld"),
                     *[str(root / f"{s}.o") for s in sources], *system, "-o", str(elf)],
                    capture_output=True, text=True)
                self.assertEqual(linked.returncode, 0, linked.stderr)
                sym = symbols(elf)
                slot = range(0x91040400, 0x92040000)
                if name == "plain":
                    for function in ("fast_fn", "flash_fn", "helper_fast", "helper_flash"):
                        self.assertIn(sym[function], slot, function)
                    continue
                itcm, dtcm, iflash = range(0x100, 0x10000), range(0x20000080, 0x20020000), range(0x080E0000, 0x08100000)
                for symbol, region in (("DMA1_Stream0_IRQHandler", itcm), ("vendor_dma_irq", itcm), ("vendor_done", itcm),
                                       ("vendor_other", slot), ("fast_fn", itcm), ("helper_fast", itcm), ("k_table", dtcm),
                                       ("g_gain", dtcm), ("g_state", dtcm), ("flash_fn", iflash),
                                       ("k_flash_table", iflash), ("helper_flash", iflash),
                                       ("__fast_text_load", slot), ("__dtcm_data_load", slot),
                                       ("__flash_text_load", slot)):
                    self.assertIn(sym[symbol], region, symbol)
                self.assertEqual(sym["__flash_text_region_start"], 0x080E0000)
                self.assertEqual(sym["__flash_text_region_end"], 0x08100000)
                self.assertEqual((sym["__flash_text_end"] - sym["__flash_text_start"]) % 32, 0)
                for vaddr, paddr, filesz in load_addresses(elf):
                    if filesz:
                        self.assertIn(paddr, slot)
                # SystemInit runs before the functions are there, so it calls nothing.
                code = subprocess.run([GCC.replace("gcc", "objdump"), "-d", "--disassemble=SystemInit", str(elf)],
                                      check=True, capture_output=True, text=True).stdout
                calls = [l for l in code.splitlines() if re.search(r"\tblx?\t|\tb\.w\t", l) and "<SystemInit" not in l]
                self.assertTrue(all("launchcore_xip_external_ram_ready" in l for l in calls), calls)

    def test_fast_function_names_are_checked(self):
        with tempfile.TemporaryDirectory() as directory:
            result = configure(Path(directory), H7_BOARD_CONFIG.format(slot_b_vector="0x91040400u"), f"""
launchcore_generate_slot_linker_scripts(
  BSP_CONFIG "${{CMAKE_SOURCE_DIR}}/board_config.h" LAYOUT_PREFIX BOARD
  OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/generated" SLOTS A {H7_ARGS}
  FAST_FUNCTIONS "bad name" OUT_APPLICATION_SCRIPTS APP_SCRIPTS)
""")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("is not a function name", output_text(result))

    @unittest.skipUnless(HAVE_ARM, "arm-none-eabi toolchain not on PATH")
    def test_h7_app_links_for_each_slot_at_its_own_address(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.assertEqual(self.generate_h7(root).returncode, 0)
            for slot, base in (("A", 0x90040000), ("B", 0x91040000)):
                script = root / f"build/generated/launchcore_application_slot{slot}.ld"
                result = link(root, script, APP_SOURCE, f"app{slot}")
                self.assertEqual(result.returncode, 0, result.stderr)
                elf = root / f"app{slot}.elf"
                sec = sections(elf)
                sym = symbols(elf)
                vector = base + 0x400
                self.assertEqual(sec[".isr_vector"][1], vector)
                self.assertEqual(sym["g_vectors"], vector)
                self.assertEqual(sym["__Vectors"], vector)
                self.assertEqual(sym["__launchcore_slot_base"], base)
                self.assertEqual(sym["__launchcore_image_header_size"], 0x400)
                self.assertEqual(entry_point(elf) & ~1, sym["Reset_Handler"])
                self.assertTrue(vector <= sym["Reset_Handler"] < base + 0x01000000)
                self.assertEqual(sym["_estack"], 0x20020000)
                # ITCM code runs at 0x100 (after the reserve), loads from the slot.
                self.assertEqual(sec[".itcm_text"][1], 0)
                self.assertEqual(sym["itcm_fn"], 0x100)
                self.assertTrue(vector < sym["__itcm_load"] < base + 0x01000000)
                segments = load_addresses(elf)
                self.assertIn((0, sym["__itcm_load"], sec[".itcm_text"][2]), segments)
                # Every byte that ends up in the image is loaded from inside the slot.
                for vaddr, paddr, filesz in segments:
                    if filesz:
                        self.assertTrue(vector <= paddr < base + 0x01000000, hex(paddr))
                self.assertEqual(sec[".data"][1], 0x24000000)
                self.assertEqual(sec[".dtcm_data"][1], 0x20000080)
                self.assertEqual(sec[".dtcm_bss"][0], "NOBITS")
                self.assertTrue(0x20000080 <= sec[".dtcm_bss"][1] < 0x20020000)
                self.assertEqual(sec[".launchcore_boot_info"], ("NOBITS", 0x20000000, 0x80))
                self.assertEqual(sym["__launchcore_boot_info_start"], 0x20000000)
                self.assertEqual(sec[".dma_nocache"][0:2], ("NOBITS", 0x30000000))
                self.assertEqual(sym["__dma_nocache_start"], 0x30000000)
                self.assertEqual(sym["__dma_buffer_start"], 0x30000000)
                self.assertEqual(sec[".ext_ram"][0:2], ("NOBITS", 0x70000000))
                self.assertEqual(sym["__ext_ram_start"], 0x70000000)
                self.assertEqual(sym["__ext_bss_start"], 0x70000000)
                # The raw binary mkimage packages starts with the vector table and
                # stays small: NOLOAD RAM never inflates it.
                binary = root / f"app{slot}.bin"
                subprocess.run([OBJCOPY, "-O", "binary", str(elf), str(binary)], check=True)
                payload = binary.read_bytes()
                self.assertLess(len(payload), 0x1000)
                self.assertEqual(int.from_bytes(payload[0:4], "little"), 0x20020000)
                self.assertEqual(int.from_bytes(payload[4:8], "little"), sym["Reset_Handler"] | 1)
                # mkimage packages each slot's link with the default (fatal)
                # vector check, both from the ELF's exact count and the estimate.
                for extra in ((), ("--elf", str(elf))):
                    packaged = mkimage(binary, root / f"app{slot}.img", base, *extra)
                    self.assertEqual(packaged.returncode, 0, packaged.stderr)
                    self.assertEqual(packaged.stderr, "")
                # A 0x200 header would leave the 166-entry table misaligned.
                misaligned = mkimage(binary, root / "bad.img", base, "--elf", str(elf),
                                     header=0x200)
                self.assertNotEqual(misaligned.returncode, 0)
            # Slot A's link packaged for slot B is refused.
            wrong_slot = mkimage(root / "appB.bin", root / "bad.img", 0x91040000,
                                 "--elf", str(root / "appA.elf"))
            self.assertNotEqual(wrong_slot.returncode, 0)
            self.assertIn("another slot", wrong_slot.stderr)

    @unittest.skipUnless(HAVE_ARM, "arm-none-eabi toolchain not on PATH")
    def test_boot_info_reader_resolves_to_the_reserved_block(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.assertEqual(self.generate_h7(root).returncode, 0)
            (root / "reader.c").write_text(r"""
#include "launchcore/boot_info.h"
extern uint32_t _estack;
void Reset_Handler(void);
__attribute__((section(".isr_vector"), used))
const void *const g_vectors[166] = { &_estack, (void *)Reset_Handler };
volatile uint32_t g_slot;
void Reset_Handler(void)
{
    launchcore_boot_info_t info;
    if (launchcore_boot_info_read(&info) == LAUNCHCORE_BOOT_INFO_OK) g_slot = info.booted_slot;
    for (;;) {}
}
""")
            elf = root / "reader.elf"
            result = subprocess.run(
                [GCC, "-mcpu=cortex-m7", "-mthumb", "-DLAUNCHCORE_BOOTLOADER_COPIES=0", "-Os", "-std=c11", "-ffunction-sections",
                 "-fdata-sections", "-nostartfiles", "-Wl,--gc-sections", "--specs=nano.specs",
                 f"-I{ROOT / 'bootloader/include'}", "-T",
                 str(root / "build/generated/launchcore_application_slotB.ld"),
                 str(root / "reader.c"), str(ROOT / "update_lib/src/boot_info_read.c"),
                 str(ROOT / "bootloader/src/crc32.c"), "-o", str(elf)],
                capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            sym = symbols(elf)
            self.assertEqual(sym["__launchcore_boot_info_start"], 0x20000000)
            self.assertIn("launchcore_boot_info_parse", sym)

    def test_slot_vector_table_must_match_header_size(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.generate_h7(Path(directory), slot_b_vector="0x91040200u")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("does not equal", output_text(result))

    def test_cortex_m7_default_rejects_a_0x200_header(self):
        with tempfile.TemporaryDirectory() as directory:
            result = configure(Path(directory), """
#define LAUNCHCORE_INTERNAL_SRAM_BASE 0x24000000u
#define LAUNCHCORE_INTERNAL_SRAM_SIZE 0x00080000u
#define APP_SLOT_A_BASE 0x08020000u
#define APP_SLOT_A_SIZE 0x00060000u
#define APP_SLOT_B_BASE 0x08080000u
#define APP_SLOT_B_SIZE 0x00060000u
#define APP_VECTOR_TABLE 0x08020200u
""", """
launchcore_generate_slot_linker_scripts(
  BSP_CONFIG "${CMAKE_SOURCE_DIR}/board_config.h" LAYOUT_PREFIX APP CPU cortex-m7
  OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/generated" SLOTS A B
  OUT_APPLICATION_SCRIPTS APP_SCRIPTS)
""")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("not aligned", output_text(result))

    def test_boot_info_at_end_of_internal_sram_shrinks_both_images(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            result = configure(root, """
#define LAUNCHCORE_INTERNAL_FLASH_BASE 0x08000000u
#define LAUNCHCORE_INTERNAL_FLASH_SIZE 0x00080000u
#define LAUNCHCORE_INTERNAL_SRAM_BASE 0x20000000u
#define LAUNCHCORE_INTERNAL_SRAM_SIZE 0x00020000u
#define LAUNCHCORE_BOOTLOADER_SIZE 0x00008000u
#define APP_SLOT_A_BASE 0x08008000u
#define APP_SLOT_A_SIZE 0x00038000u
#define APP_SLOT_B_BASE 0x08040000u
#define APP_SLOT_B_SIZE 0x00038000u
""", """
launchcore_generate_slot_linker_scripts(
  BSP_CONFIG "${CMAKE_SOURCE_DIR}/board_config.h" LAYOUT_PREFIX APP CPU cortex-m4
  OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/generated" SLOTS A B
  BOOT_INFO_ADDRESS 0x2001FF80
  OUT_APPLICATION_SCRIPTS APP_SCRIPTS OUT_BOOTLOADER_SCRIPT BOOT_SCRIPT)
""")
            self.assertEqual(result.returncode, 0, output_text(result))
            generated = root / "build/generated"
            app_b = (generated / "launchcore_application_slotB.ld").read_text()
            self.assertIn("FIRMWARE_FLASH (rx) : ORIGIN = 0x8040200, LENGTH = 0x37e00", app_b)
            self.assertIn("FIRMWARE_RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x1ff80", app_b)
            self.assertIn("LAUNCHCORE_BOOT_INFO (rw) : ORIGIN = 0x2001ff80, LENGTH = 0x80", app_b)
            boot = (generated / "launchcore_bootloader.ld").read_text()
            self.assertIn("BOOTLOADER_RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 0x1ff80", boot)

    def test_boot_info_must_sit_at_a_region_edge(self):
        with tempfile.TemporaryDirectory() as directory:
            result = configure(Path(directory), """
#define LAUNCHCORE_INTERNAL_SRAM_BASE 0x20000000u
#define LAUNCHCORE_INTERNAL_SRAM_SIZE 0x00020000u
#define APP_SLOT_A_BASE 0x08008000u
#define APP_SLOT_A_SIZE 0x00038000u
""", """
launchcore_generate_slot_linker_scripts(
  BSP_CONFIG "${CMAKE_SOURCE_DIR}/board_config.h" LAYOUT_PREFIX APP
  OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/generated" SLOTS A
  BOOT_INFO_ADDRESS 0x20001000 OUT_APPLICATION_SCRIPTS APP_SCRIPTS)
""")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("first or last", output_text(result))

    @unittest.skipUnless(HAVE_ARM, "arm-none-eabi toolchain not on PATH")
    def test_single_region_folds_tcm_sections_and_refuses_dma_buffers(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            result = configure(root, """
#define LAUNCHCORE_INTERNAL_SRAM_BASE 0x20000000u
#define LAUNCHCORE_INTERNAL_SRAM_SIZE 0x00020000u
#define APP_SLOT_A_BASE 0x08008000u
#define APP_SLOT_A_SIZE 0x00038000u
""", """
launchcore_generate_slot_linker_scripts(
  BSP_CONFIG "${CMAKE_SOURCE_DIR}/board_config.h" LAYOUT_PREFIX APP
  OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/generated" SLOTS A
  OUT_APPLICATION_SCRIPTS APP_SCRIPTS)
""")
            self.assertEqual(result.returncode, 0, output_text(result))
            script = root / "build/generated/launchcore_application_slotA.ld"
            linked = link(root, script, PLAIN_APP_SOURCE, "plain")
            self.assertEqual(linked.returncode, 0, linked.stderr)
            sec = sections(root / "plain.elf")
            sym = symbols(root / "plain.elf")
            self.assertEqual(sec[".isr_vector"][1], 0x08008200)
            self.assertNotIn(".dtcm_bss", sec)
            self.assertNotIn(".launchcore_boot_info", sec)
            self.assertTrue(sec[".bss"][1] <= sym["g_folded_bss"] < sec[".bss"][1] + sec[".bss"][2])
            refused = link(root, script, PLAIN_APP_SOURCE, "dma", "WANT_DMA")
            self.assertNotEqual(refused.returncode, 0)
            self.assertIn("no DMA_REGION is configured", refused.stderr)

    def test_existing_single_script_outputs_are_unchanged(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            result = configure(root, """#pragma once
#define LAUNCHCORE_INTERNAL_FLASH_BASE 0x08000000u
#define LAUNCHCORE_INTERNAL_FLASH_SIZE (512u * 1024u)
#define LAUNCHCORE_INTERNAL_SRAM_BASE 0x20000000u
#define LAUNCHCORE_INTERNAL_SRAM_SIZE (112u * 1024u)
#define LAUNCHCORE_BOOTLOADER_SIZE (16u * 1024u)
#define TEST_SLOT_A_BASE 0x08004000u
#define TEST_SLOT_A_SIZE 0x00074000u
#define TEST_VECTOR_TABLE 0x08004200u
""", """
launchcore_generate_linker_scripts(BSP_CONFIG "${CMAKE_SOURCE_DIR}/board_config.h"
  LAYOUT_PREFIX TEST OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/generated"
  OUT_BOOTLOADER_SCRIPT BOOT_SCRIPT OUT_APPLICATION_SCRIPT APP_SCRIPT)
""")
            self.assertEqual(result.returncode, 0, output_text(result))
            for name in ("launchcore_application.ld", "launchcore_bootloader.ld"):
                self.assertEqual((root / "build/generated" / name).read_bytes(),
                                 (ROOT / "tests/fixtures/linker" / name).read_bytes(), name)

    def test_existing_generator_cpu_option_enforces_cortex_m7_alignment(self):
        with tempfile.TemporaryDirectory() as directory:
            result = configure(Path(directory), """
#define LAUNCHCORE_INTERNAL_FLASH_BASE 0x08000000u
#define LAUNCHCORE_INTERNAL_FLASH_SIZE 0x00200000u
#define LAUNCHCORE_INTERNAL_SRAM_BASE 0x24000000u
#define LAUNCHCORE_INTERNAL_SRAM_SIZE 0x00080000u
#define LAUNCHCORE_BOOTLOADER_SIZE 0x00020000u
#define TEST_SLOT_A_BASE 0x08020000u
#define TEST_SLOT_A_SIZE 0x000E0000u
#define TEST_VECTOR_TABLE 0x08020200u
""", """
launchcore_generate_linker_scripts(BSP_CONFIG "${CMAKE_SOURCE_DIR}/board_config.h"
  LAYOUT_PREFIX TEST OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/generated" CPU cortex-m7
  OUT_BOOTLOADER_SCRIPT BOOT_SCRIPT OUT_APPLICATION_SCRIPT APP_SCRIPT)
""")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("not aligned", output_text(result))


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
