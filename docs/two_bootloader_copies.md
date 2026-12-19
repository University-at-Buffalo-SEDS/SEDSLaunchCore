# Two bootloader copies

With one bootloader in sector 0, an update rewrites the code the chip starts
from. A power loss at that moment, or a new bootloader that does not work,
leaves a board that only a debugger can repair.

With `LAUNCHCORE_BOOTLOADER_COPIES 1` there are two copies and a small *first
stage* in sector 0. The first stage starts a copy and does nothing else. It is
written once over SWD and never updated, so no update touches the code the chip
starts from. It is the default on every chip since 4.0.0 (STM32H7, G4, H5,
U5, L5); a board without room for two copies opts out with
`LAUNCHCORE_BOOTLOADER_COPIES 0`. H7-Prototype is the hardware reference.

## How an update goes

1. The application writes the new bootloader into the copy that does not run,
   through the same `launchcore_bundle_update_*()` calls as before.
2. After the reset the running bootloader checks CRC-32, SHA-256 and the
   signature. Then it marks the copy TRIED, asks the first stage to start it
   once, and resets.
3. The first stage starts the new copy on trial, with a watchdog of about 32 s.
   The new bootloader starts the application as usual.
4. `launchcore_confirm_boot()` in the application marks the copy CONFIRMED. From
   then on it is the one that starts.

Any reset before step 4 (a crash, a hang, a power loss) goes back to the old
copy. That one finds the TRIED mark, records the update as failed
(`LAUNCHCORE_UPDATE_REASON_NOT_CONFIRMED`) and starts the application. A bad
bootloader is therefore never tried twice, and a bad bundle never keeps a board
in recovery. The old copy stays in flash until the next update replaces it, and
no update is accepted while the running copy is still unconfirmed.

If neither copy is usable the first stage starts the chip's own ROM loader
(USB DFU and UART on the STM32H7). The ROM loader uses the first 16 KiB of SRAM
on every family (AN2606), so the hand-off block there does not survive it.

## The first stage

`bootloader/first_stage/first_stage.c`, less than 1 KiB, one source for every
family; the chip values are in `first_stage_chips.h`. It has no
variables, sets up no clocks, uses no interrupts and no library, and never
writes to flash. It checks the CRC-32 only: the signature is checked by the
running bootloader before a copy is ever tried, and whoever can write internal
flash could replace the first stage as well.

**It is frozen.** Boards keep the first stage they were built with. The layout
in `launchcore/first_stage.h`, the two copy addresses, the RAM address the
bootloader runs from and the hand-off address may not change for a board type
once boards are in use.

## Chip families

| Family | `CHIP` | Torn flash word reads as | Flash word | ROM loader |
| --- | --- | --- | --- | --- |
| STM32H72x/73x | `STM32H7` | bus fault, other data | 32 B | 0x1FF00000 |
| STM32G4 | `STM32G4` | NMI (FLASH_ECCR.ECCD), maybe the stored data | 8 B | 0x1FFF0000, system memory remapped first |
| STM32H5 | `STM32H5` | NMI (FLASH_ECCDETR.ECCD) | 16 B | 0x0BF97000; H543/553: `SYSTEM_LOADER 0x0BFA4000` |
| STM32U5 | `STM32U5` | NMI (FLASH_ECCR.ECCD) | 16 B | 0x0BF90000 |
| STM32L5 | `STM32L5` | NMI (FLASH_ECCR.ECCD) | 8 B | 0x0BF90000 |

TrustZone must be off (TZEN = 0) on the M33 families: the first stage uses
the non-secure addresses.

On the ECC families a double ECC error is an NMI, which no mask stops, and the
read may still give the stored data: a mark torn in its ECC bits can read as
set. So:

- the first stage handles the NMI itself and does not use a copy or mark read
  while it happened (it notes it in the top word of its own stack);
- it clears the ECC flags before it reads, because a left-over single-error
  flag stops a double error from being flagged (RM0456 7.3.2);
- the board sets `LAUNCHCORE_FLASH_ECCR` and `LAUNCHCORE_FLASH_ECC_FLAGS`
  (H5 also `LAUNCHCORE_FLASH_ECCC_REG`/`_FLAG` for FLASH_ECCCORR, G4 also
  `LAUNCHCORE_FLASH_ACR` so the guard flushes the flash data cache, U5/H5
  with the ICACHE on `LAUNCHCORE_FLASH_ICACHE_CR`; a G4 or H5 build without its
  extra stops with an error) and calls
  `launchcore_flash_ecc_nmi()` from `NMI_Handler` in the bootloader *and* the
  application, in addition to its own NMI work (clock security system etc.).
  `launchcore/read_guard.h` then clears the flags before each guarded read and
  sees a torn mark there too. Without it a torn word stops the chip in the
  default NMI handler, so with two copies a firmware build must say how a torn
  word reads: `LAUNCHCORE_FLASH_TORN_BUS_FAULT 1` on the STM32H7, the ECC
  settings on the others; `config.h` stops otherwise;
- G4: the flash data cache is on after reset and would answer a torn word from
  a line read earlier, without an NMI; the first stage turns it off while it
  reads and back on before the jump;
- ECC does not flag every torn write (a word next to erased data may read back
  silently, RM0440 3.3.2): the CRC-32 of the copy and the eight equal words of
  a mark are what decide.

Other things to check per board:

- With the SRAM ECC/parity option bits on (G4 SRAM_PE, U5 SRAM2_ECC, H5 SRAM
  ECC), the hand-off block and the first stage's stack must not be in that
  SRAM: an SRAM error would be one more NMI the first stage takes for flash.
- `launchcore_add_first_stage()` refuses a `STACK` whose 512 bytes below it
  overlap `RAM_BASE`..`RAM_BASE + COPY_SIZE` or the hand-off block.

- The hand-off block must survive a reset: on U5 and L5 the option bits
  SRAM_RST / SRAM2_RST must leave SRAM unerased (the factory setting does).
- U5: an application must not set RCC_BDCR.LSIPREDIV. It divides the LSI by
  128, and the trial watchdog would then take about 70 minutes instead of 32 s.
- The bootloader runs from SRAM, so `LAUNCHCORE_BOOTLOADER_RAM_BASE` needs
  room for the whole image plus `.bss` and stack.

## Moving a board to LaunchCore 4

Two copies are the default from 4.0.0. In the LaunchCore configuration that the
bootloader *and* the application include, every board adds one of:

- `#define LAUNCHCORE_BOOTLOADER_COPIES 0`: stays a single bootloader (a board
  without room for two copies);
- the two-copy set-up below, including the torn-word setting
  (`LAUNCHCORE_FLASH_TORN_BUS_FAULT 1` on the STM32H7).

A firmware build that does neither stops in `config.h` with a message saying so.

## Setting up a board

| What | Where |
| --- | --- |
| `LAUNCHCORE_BOOTLOADER_COPIES 1` | the configuration of the bootloader *and* the application |
| `LAUNCHCORE_FIRST_STAGE_HANDOFF` | 16 bytes of RAM that nothing else uses between the bootloader's start and a reset (H7: 0x20000080, behind the boot-info block) |
| `LAUNCHCORE_BOOTLOADER_RAM_BASE` | where the bootloader runs (H7: AXI SRAM, 0x24000000) |
| `LAUNCHCORE_BOOT_INFO_ENABLE 1` | the application learns from it which copy runs |
| bootloader linker script | `linker_bootloader_ram.ld` of the template |
| sources | add `bootloader/src/bootloader_copies.c` to both images |
| first stage | `launchcore_add_first_stage(... CHIP <family>)` in `cmake/launchcore_stm32.cmake` |
| torn words | STM32H7: `LAUNCHCORE_FLASH_TORN_BUS_FAULT 1`. ECC families: `LAUNCHCORE_FLASH_ECCR`, `LAUNCHCORE_FLASH_ECC_FLAGS` (+ H5 `LAUNCHCORE_FLASH_ECCC_REG`/`_FLAG`, G4 `LAUNCHCORE_FLASH_ACR`), and `launchcore_flash_ecc_nmi()` in both `NMI_Handler`s |
| SWD file | `tools/mkbootfactory.py` after signing: first stage and both copies, marked CONFIRMED, as one `.hex` |

The storage driver of the application calls
`launchcore_bootloader_copies_layout()` with
`launchcore_bootloader_copies_from_boot_info().running`, so that the staging
area is the copy that does not run. It must allow writes there, and to the last
32 bytes of the running copy (the CONFIRMED mark), and nowhere else in the two.

A copy holds an image of up to its size minus 320 bytes.

The application should call `launchcore_confirm_boot()` on every healthy start,
not only after its own update: a bootloader update alone needs it too. If the
application does not use the watchdog, it still has to feed it while a
bootloader is on trial.

## Moving a board over

The bootloader image is linked differently, so an old single bootloader refuses
it. A board therefore needs the SWD file once. Settings, metadata and the
application stay. After that, updates go over the normal link.

Sector 0 can then be write-protected for good: updates no longer touch it.

## Verified on hardware

On H7-Prototype (STM32H735): start of either copy, a signed update through trial
and confirmation, a forged bundle, and a hung trial bootloader that the watchdog
ends. The rest, including power loss at every single flash operation, runs in
`tests/unit/test_bootloader_copies.c` with the real first stage on a simulated
flash, once per family. The G4, H5, U5 and L5 first stages are not yet run on
hardware.

One finding to keep in mind for other hand-offs through RAM: RAM with ECC holds
the last words written in a buffer, and a reset discards them. Read them back
before the reset; a barrier is not enough.
