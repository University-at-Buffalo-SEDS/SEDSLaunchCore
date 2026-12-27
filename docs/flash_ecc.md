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

## Limits

- **One flag check per read call.** The guard clears the flags before a read
  and checks them after it. A read covers up to 256 B or a whole metadata
  record, so it spans several flash words. An ECCC (single error, corrected)
  recorded by an earlier word of the same read can keep a later ECCD from
  being recorded: the flash holds the first error's address and flags until
  they are cleared (RM0456 7.3.2 for the U5; the other families record errors
  the same way). That later double error still raises its NMI, and the
  data is still checked by its CRC, hash or signature, so the read is still
  rejected as damaged. "Every ECCD is caught" is not literally true, though:
  such a read may not be zeroed or counted.
- **No address check.** A double error during a guarded read counts as damage
  of that read wherever the flash reports it, as the boards' store handlers do.
  A double error in a code fetch inside the window (bootloader code in user
  flash) therefore zeroes the read too. With `LAUNCHCORE_VERIFY_AT_BOOT` that
  can mark a good slot BAD; on a board with one slot that ends in recovery.
  A lasting double error in bootloader code cannot boot anyway.
- **Vector table without `LAUNCHCORE_VERIFY_AT_BOOT`.** A build with
  `LAUNCHCORE_VERIFY_AT_BOOT 0` reads the image's stack pointer and reset
  vector in `launchcore_jump_to_image()` (`bootloader/src/boot_jump.c`) directly,
  outside the guard. A torn word there takes the "anything else" NMI path:
  a reset, and the next boot reads it again, a reset loop rather than
  recovery. With `LAUNCHCORE_VERIFY_AT_BOOT` (the default) the slot is read
  and checked through the guard first, so a torn vector table is rejected
  before the jump.
- **Storage errors (not ECC).** On `ERR_STORAGE`,
  `launchcore_metadata_read_latest()` writes the default record to its output.
  The boot flow in `main.c` goes to recovery on that status, but other callers
  (`update_lib`, `recovery_install.c`, `bootloader_update.c`,
  `recovery_lcrp.c`) ignore it, and some commit what they read: on a storage
  error they would commit the default record over metadata that may be intact.
  An internal-flash driver's read does not fail, so this cannot happen on
  internal-flash boards. A board whose metadata is on external flash must
  check the status before committing.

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

STM32H7: not picked by part macro; the board sets
`LAUNCHCORE_FLASH_TORN_BUS_FAULT 1`, and every H7 build with two bootloader
copies must set it. The guard then masks interrupts with FAULTMASK and ignores
bus faults (BFHFNMIGN) during each read, so a storage driver that waits on
`HAL_GetTick()` (an external flash) must not need the tick to advance while it
reads. Any bus fault during a guarded read counts as damage of that read,
including one from an external memory bus (OCTOSPI/HyperBus), not only a torn
internal flash word. The ECC handling does not use VREFBUF and touches no
option byte or clock on any family.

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
check, on a spare G4, H5 and U5 board (not a flight board): make a torn
metadata word, either by cutting power during a metadata commit or by stopping
a flash word program halfway over SWD (reset from the debugger during the
program), until a boot shows `launchcore_boot_ecc_reads` above 0. The board
must not hang: it boots the image the other metadata page names, and the next
commit rewrites the torn page.
