"""tools/launchcore_flash_layout.py: what a factory flash erases on each board
layout, and the programmer arguments it produces."""
import pathlib
import sys

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "tools"))
import launchcore_flash_layout as fl  # noqa: E402

# board_config.h excerpts of the SEDS boards (2026-12-01).
G4 = """
#define LAUNCHCORE_STM32_FAMILY "STM32G4"
#define LAUNCHCORE_INTERNAL_FLASH_BASE 0x08000000u
#define LAUNCHCORE_FLASH_ERASE_SIZE 0x00000800u
#define BOARD_METADATA0_BASE 0x0807E000u
#define BOARD_METADATA1_BASE 0x0807E800u
#define BOARD_PERSIST_BASE 0x0807F000u
#define BOARD_PERSIST_SIZE 0x00001000u
"""
ACTUATOR = G4.replace("BOARD_", "ACTUATOR_")
U5 = """
#define LAUNCHCORE_INTERNAL_FLASH_BASE 0x08000000u
#define LAUNCHCORE_INTERNAL_FLASH_SIZE (2048u * 1024u)
#define LAUNCHCORE_FLASH_ERASE_SIZE 0x00002000u
#define BOARD_METADATA0_BASE 0x081F8000u
#define BOARD_METADATA1_BASE 0x081FA000u
#define BOARD_PERSIST_BASE 0x081FC000u
#define BOARD_PERSIST_SIZE 0x00004000u
"""
H5 = """
#define LAUNCHCORE_INTERNAL_FLASH_BASE 0x08000000u
#define LAUNCHCORE_FLASH_ERASE_SIZE 0x00002000u
#define BOARD_METADATA0_BASE 0x08078000u
#define BOARD_METADATA1_BASE 0x0807A000u
#define BOARD_PERSIST_BASE 0x0807C000u
#define BOARD_PERSIST_SIZE 0x00004000u
"""
H7 = """
#define LAUNCHCORE_INTERNAL_FLASH_BASE 0x08000000u
#define BOARD_INTERNAL_SECTOR_BYTES 0x00020000u
#define BOARD_METADATA0_BASE 0x08020000u
#define BOARD_METADATA1_BASE 0x08040000u
#define BOARD_METADATA_BYTES 0x00020000u
#define BOARD_PERSIST_BASE 0x08060000u
#define BOARD_PERSIST_SIZE 0x00040000u
"""


@pytest.mark.parametrize("text, persist, keep", [
    # G4 (Valve, Power, RF, gateway; Actuator's ACTUATOR_ prefix): 2 KiB pages 252-255.
    (G4, [(0x0807E000, 0x2000, range(252, 256))], [(0x0807E000, 0x1000, range(252, 254))]),
    (ACTUATOR, [(0x0807E000, 0x2000, range(252, 256))], [(0x0807E000, 0x1000, range(252, 254))]),
    # U5 (DAQ, 2 MiB dual bank): bank 2 pages continue after bank 1, 252-255
    # (the pages the DAQ was repaired with on 2026-11-30).
    (U5, [(0x081F8000, 0x8000, range(252, 256))], [(0x081F8000, 0x4000, range(252, 254))]),
    # H5 (FC, 512 KiB dual bank, 8 KiB sectors): 60-63.
    (H5, [(0x08078000, 0x8000, range(60, 64))], [(0x08078000, 0x4000, range(60, 62))]),
    # H7 (H7-Prototype, 128 KiB sectors 1-4).
    (H7, [(0x08020000, 0x80000, range(1, 5))], [(0x08020000, 0x40000, range(1, 3))]),
])
def test_factory_erase_ranges(text, persist, keep):
    layout = fl.FlashLayout.from_text(text)
    for erase_persist, expected in ((True, persist), (False, keep)):
        regions = layout.factory_erase(erase_persist)
        assert [(r.base, r.size, r.pages) for r in regions] == expected


def test_metadata_alone_when_store_is_not_adjacent():
    text = G4.replace("0x0807F000u", "0x08070000u")
    regions = fl.FlashLayout.from_text(text).factory_erase(True)
    assert [(r.base, r.size) for r in regions] == [(0x08070000, 0x1000), (0x0807E000, 0x1000)]
    assert fl.FlashLayout.from_text(text).factory_erase(False)[0].label == \
        "LaunchCore metadata0 + LaunchCore metadata1"


def test_programmer_arguments():
    regions = fl.FlashLayout.from_text(U5).factory_erase(True)
    assert fl.stm32prog_erase_args(regions) == ["-e", "252", "253", "254", "255"]
    assert fl.stm32prog_erase_args([]) == []
    assert fl.st_flash_erase_commands(regions) == [["st-flash", "erase", "0x081f8000", "32768"]]
    assert fl.openocd_erase_commands(regions) == ["flash erase_address 0x081f8000 0x8000"]
    assert fl.jlink_erase_commands(regions) == ["Erase 0x081F8000 0x08200000"]
    assert "pages 252-255" in regions[0].describe()


def test_image_covers():
    layout = fl.FlashLayout.from_text(G4)
    metadata = layout.factory_erase(False)
    assert fl.image_covers(0x7F000, 0x08000000, metadata)
    assert not fl.image_covers(0x7E000 + 156, 0x08000000, metadata)  # old factory image: record only
    assert not fl.image_covers(0x1000, 0x08004000, metadata)  # application image


@pytest.mark.parametrize("text, message", [
    (G4.replace("0x0807E800u", "0x0807E400u"), "not whole flash pages"),
    (G4.replace("0x0807F000u", "0x0807E800u"), "overlap"),
    (G4.replace("#define BOARD_PERSIST_SIZE 0x00001000u", ""), "PERSIST_SIZE"),
    (G4 + "#define OTHER_METADATA0_BASE 0x08000000u\n", "more than one"),
])
def test_bad_layouts(text, message):
    with pytest.raises(fl.LayoutError, match=message):
        fl.FlashLayout.from_text(text)
