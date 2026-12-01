# Flashing Through the Bootloader

`tools/launchcore_flash.py` factory-flashes a board the way H7-Prototype's
`./build.py flash` does, for any LaunchCore board, including boards whose
slots live in external QSPI/OCTOSPI/HyperFlash that the SWD programmer cannot
write: only the bootloader goes over SWD, everything else goes through the
bootloader itself.

| Stage | Link | What happens |
| --- | --- | --- |
| 1 `bootloader` | SWD | device id check, erase the metadata sectors (so the new bootloader starts in recovery; optionally the persistent store too), program + verify the bootloader, reset |
| 2 `app` | LCRP | CAPS (revision, signing mode, key ids, slot A, device UID); the image's signing state is checked against the bootloader **before** any byte is sent; BEGIN/DATA/FINISH with FINISH_STAY |
| 3 `provision` | LCRP | PROV_STATUS, then a provisioning blob (entries from the command line or profile, secrets from the key file) signed with the key file, bound to the MCU UID, sequence one past the board's |
| 4 `verify` | LCRP | PROV_STATUS digest equals the blob sent; RESET into the application |
| 5 `protect` | SWD | only with `--protect`: WRP / RDP 1 / RDP 2, see [Protection](#protection) |

`--stage all` (default) runs 1-4, `--stage lcrp` runs 2-4, or list stages
(`--stage app,verify`). `--dry-run` prints every programmer command and LCRP
step and touches nothing. A board running an LCRP revision 1 bootloader still
gets stage 2 (it resets after FINISH); stages 3-4 need revision 2.

## Board profile

```json
{
  "name": "h7-prototype",
  "device_id": "0x483",
  "programmer": {"tool": "stm32cubeprogrammer", "connect": "port=SWD mode=UR"},
  "bootloader": {"file": "build/Bootloader.bin", "address": "0x08000000", "max_size": "0x20000"},
  "erase_sectors": [1, 2],
  "persist_sectors": [3, 4],
  "slot_a_base": "0x90040000",
  "app": "build/app.slotA.launchcore.img",
  "recovery": {"port": "/dev/ttyACM0", "baud": 115200, "wait": 30},
  "signing": {"public_keys": ["keys/seds-signing.pub"]},
  "provision": {"entries": ["e2e-key=secret:e2e-sweet-v6"]},
  "protect": {"wrp": ["nWRP0=0"], "rdp1": ["RDP=0xBB"], "rdp2": ["RDP=0xCC"], "allow_rdp2": false}
}
```

Paths are relative to the profile. `programmer.tool` is
`stm32cubeprogrammer` (default; device-id check, option bytes) or `openocd`
(`"configs": ["interface/stlink.cfg", "target/stm32g4x.cfg"]`; no device-id
check, no option bytes). `erase_sectors` are the metadata sectors (bank-0
sector or page numbers as the programmer counts them). `signing.public_keys`
lets the tool refuse a board whose bootloader trusts none of them; with the
team-wide key every profile lists the same `keys/seds-signing.pub`. A board
on a no-sign bench bootloader takes the signed release image as is (the tool
warns that nothing is verified). Examples:
`examples/flash_profiles/`.

```sh
python3 tools/launchcore_flash.py --profile board.flash.json \
    --key-file keys/seds-signing.lckey --provision-entry device-name=str:h7-001
```

Useful options: `--app`, `--bootloader`, `--port`, `--manual-reset` (press
RESET instead of an SWD reset to catch the listen window), `--erase-persist`,
`--provision-sequence`, `--no-bind-uid`, `--programmer-cli`. `build.py flash
--tool launchcore --profile P [--image app.img]` forwards to it.

The tool needs `pyserial` (and `cryptography` for signed provisioning); it
installs them into the LaunchCore venv before stage 1 if they are missing.

## Boards with external flash and RAM

Nothing in the flow depends on where slot A is. What a board needs:

- **Bootloader in internal flash**, storage driver routing slot addresses to
  the external-flash backend (`storage_route.c`; the HyperBus template is the
  reference). The bootloader keeps the external flash in indirect
  (register) mode while it erases and programs, and enables memory-mapped
  mode only just before jumping to an XIP image (`enable_memory_mapped()`),
  so recovery writes never race with execution from the same chip.
- **External RAM** brought up by `platform_external_ram_init()` before
  `main()` uses it; nothing in recovery needs it.
- `LAUNCHCORE_LCRP_WRITE_ALIGN` = the external flash program unit (16 for the
  S26HL512T ECC unit); the host always sends multiples of 16, and the route's
  `PARTIAL_UNIT` flag pads the final unit.
- Lazy slot erase (`LAUNCHCORE_STORAGE_ROUTE_LAZY_ERASE`) so BEGIN does not
  erase 16 MiB up front (the host allows 120 s for BEGIN anyway).
- Slot bases above `0x90000000` need nothing special: LCRP carries 32-bit
  addresses, refuses an image linked for another slot at the first DATA, and
  verifies CRC, SHA-256 and the Ed25519 signature by reading the external
  slot back through the storage driver.
- A **provisioning region in internal flash** (not in external flash: RDP
  does not cover it).

`tests/unit/test_lcrp_external_flash.c` runs this flow against the H7 route
table with NOR-flash mocks. [porting_guide.md](porting_guide.md#flashing-boards-with-external-memory)
lists the porting steps.

## Protection

`--protect wrp|rdp1|rdp2` adds stage 5. Without `--apply-protection` it only
prints the plan: the option-byte read-back command and each `-ob` command.
With it:

1. Every confirmation is asked **first**: `yes` for WRP and RDP 1, and for
   RDP 2 the exact phrase `PERMANENTLY LOCK <profile name>`. A wrong answer
   stops before anything is written.
2. RDP 2 additionally requires `"allow_rdp2": true` in that board's profile.
   It is never a default anywhere.
3. Device id check, option-byte read-back, WRP, RDP 1, (RDP 2), read-back.
4. Power-cycle the board and read the option bytes again.

The `-ob` assignments come from the profile because their names differ per
family and CLI version; compare them with `STM32_Programmer_CLI -c port=SWD
-ob displ` on the first board. What each level gives with signed images and
provisioned secrets is in
[security_model.md](security_model.md#readout-protection-with-this-key-model).
Flash and provision the board, and test bootloader self-update, **before**
raising RDP: at level 1 a new bootloader needs a full regression (mass erase,
including the provisioning record), at level 2 never again.

## Factory images on internal-flash boards

Boards whose bootloader, slot and metadata all sit in internal flash write one
flat factory image over SWD or DFU (`tools/mkfactory.py`, the boards'
`build.py flash`). Two rules keep its metadata record in charge:

1. **The image covers both metadata pages.** `mkfactory.py --metadata1-base
   <addr> --metadata-size <page>` pads metadata0's sequence-1 record with 0xFF
   to its page end and adds metadata1 as a whole page of 0xFF. Programmers
   erase every page an image covers, so flashing the image clears a record an
   older firmware left in either page. Without it, an older record with any
   sequence above 1 wins and names an image that is no longer in Slot A
   (DAQ, 2026-11-30: sequence 174 in metadata1).
2. **The flash erases both metadata pages explicitly** before writing, plus
   the persistent store unless the user keeps it, so the result does not
   depend on how a programmer handles 0xFF data. `tools/launchcore_flash_layout.py`
   (copied into every board as `cmake/launchcore_flash_layout.py`) reads the
   layout from `Bootloader/board_config.h` and builds the erase arguments:
   STM32_Programmer_CLI `-e <pages>`, `st-flash erase <addr> <size>`, OpenOCD
   `flash erase_address`, J-Link `Erase`. Page numbers are global from the
   flash base (bank 2 continues after bank 1 on dual-bank U5/H5).

An application-only flash (the packaged image at Slot A) erases neither
metadata page: the bootloader adopts a valid new image as a pending trial
([boot_flow.md](boot_flow.md#adopting-a-newly-flashed-image)).
