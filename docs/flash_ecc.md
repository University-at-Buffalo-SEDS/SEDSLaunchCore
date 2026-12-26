# Flash ECC in the bootloader

A power loss while a flash word is programmed can leave a word whose ECC no
longer matches its data. Such a word appears wherever LaunchCore or the
application writes flash: a metadata commit (also the trial-boot counter, which
is part of the metadata record), an image the application was staging, a
delta or bundle being written.

On the STM32G4, H5, U5 and L5 reading such a word sets ECCD and raises an NMI,
and the data may even read as stored. A bootloader without its own NMI
handler runs the startup file's `Default_Handler`, an endless loop. The board
then hangs on every boot, because every boot reads the same word (a DAQ board,
2026-09-22: `FLASH_ECCR=0x802fa000`, metadata page 1 at `0x081FA000`, recovered
only by erasing that page over SWD). On the STM32H7 the same word is a bus
fault.

## What the bootloader does

`bootloader/src/main.c` (the bootloader only; the application never compiles
it):

- Right before `launchcore_storage_init()` it wraps the driver the board
  registered: every `read()` of the boot flow runs inside
  `launchcore_read_guard_begin()`/`_end()` (`launchcore/read_guard.h`). A read
  that hit a double error returns `LAUNCHCORE_STORAGE_OK` with its buffer
  **zeroed**, and `launchcore_boot_ecc_reads` counts it (for the debugger).
- Zero fails every magic, CRC, hash and signature check, so each caller runs
  the path it already has for damaged content:

  | Read | Result of a double error |
  |---|---|
  | metadata page | the page is invalid: the other page's record, or the default record (as for blank metadata: recovery). The torn page is then the older one, so the next commit erases and rewrites it. |
  | trial-boot counter (metadata commit) | a commit cut by a power loss leaves the older record: the attempt is counted again at the next boot. The jump comes only after the commit, so no attempt runs uncounted. |
  | slot header or payload | pending slot rejected (as a bad image), confirmed slot rejected and the other slot booted (`LAUNCHCORE_VERIFY_AT_BOOT`), never adopted |
  | staged application, delta, bundle, bootloader update | the staged package fails its check before anything is erased and is rejected; the installed image boots |
  | provisioning, recovery install | the record or image is invalid |

  A read error status would be wrong here: the boot loop treats a storage error
  as "not proof of a bad image" and holds in recovery without falling back.
- `NMI_Handler` (G4/H5/U5/L5): a double error in user flash while a guarded read
  runs is cleared and counted (`launchcore_flash_ecc_nmi()`), and the handler
  returns. The late NMI of a double error the guard already found (ECCD already
  cleared) returns once. Anything else resets with `platform_system_reset()`,
  where the startup file's handler looped forever: a double error in system
  flash, OTP, OBK or the H5 high-cycle data area (`LAUNCHCORE_FLASH_ECC_FOREIGN`),
  one outside a guarded read (bootloader code itself), clock security. A board
  whose bootloader has its own NMI handler sets `LAUNCHCORE_BOARD_NMI_HANDLER`
  and calls `launchcore_flash_ecc_nmi()` from it.

A bootloader with a vector table of its own (not the CubeMX startup file,
whose `NMI_Handler` entry is weak) must point the NMI entry at `NMI_Handler`;
otherwise the linker drops this handler and the NMI still runs the board's
loop.

## Registers

`launchcore/flash_ecc_chips.h` holds them per family, picked by the CMSIS part
macro the bootloader target defines, when the board sets no
`LAUNCHCORE_FLASH_ECCR` (set `LAUNCHCORE_FLASH_ECC_AUTO 0` to get none). The
values are the first stage's (`first_stage_chips.h`), TrustZone off:

| Family | ECCD in | Also | Foreign areas |
|---|---|---|---|
| G4 (RM0440) | FLASH_ECCR 0x40022018 | FLASH_ACR: data cache flushed before each read | SYSF_ECC |
| U5 (RM0456) | FLASH_ECCR 0x40022030 | ICACHE invalidated | SYSF_ECC |
| L5 (RM0438) | FLASH_ECCR 0x40022030 | ICACHE invalidated | SYSF_ECC |
| H5 (RM0481) | FLASH_ECCDETR 0x40022104 | ECCC in FLASH_ECCCORR; ICACHE invalidated | OBK, DATA, SYSF, OTP |

STM32H7: not automatic. The board opts in with
`LAUNCHCORE_FLASH_TORN_BUS_FAULT 1`; the guard then masks interrupts with
FAULTMASK and ignores bus faults (BFHFNMIGN) during each read, so a storage
driver that waits on `HAL_GetTick()` (an external flash) must not need the
tick to advance while it reads. No VREFBUF, option byte or clock is touched on
any family.

## Cost

Per read: the guard's register accesses (on the G4 a data cache flush, on the
U5/H5/L5 an ICACHE invalidation) and, after a double error, a `memset`. About a
few hundred bytes of bootloader flash and a copy of the storage driver
(7 pointers) in RAM. The application is unchanged; its NMI handling is the
board's.

## Tests

`tests/unit/test_boot_ecc.c`, once per family (G4, U5, L5, H5 part macros):
the real boot flow on the RAM mock with torn 16-byte words (the data reads as
stored, ECCD set, the NMI taken at once, after the read or never): the newest
metadata page torn, both pages torn, a power loss at every word of a
trial-counter commit, a torn pending image, a torn confirmed image with a valid
rollback image, a torn staged application, and NMIs that must reset. Against
the 4.0.0 `main.c` the first case already hangs in the NMI handler.

Not proved on the host: the real NMI timing and register behaviour. Bench
check: on a board, cut power during a metadata commit (or stop a flash word
program halfway with a reset from the debugger) until a boot shows
`launchcore_boot_ecc_reads` above 0; the board must boot the image the other
metadata page names.
