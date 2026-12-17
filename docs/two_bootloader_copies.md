# Two bootloader copies

With one bootloader in sector 0, an update rewrites the code the chip starts
from. A power loss at that moment, or a new bootloader that does not work,
leaves a board that only a debugger can repair.

With `LAUNCHCORE_BOOTLOADER_COPIES 1` there are two copies and a small *first
stage* in sector 0. The first stage starts a copy and does nothing else. It is
written once over SWD and never updated, so no update touches the code the chip
starts from. Used on the STM32H7 + HyperBus template; H7-Prototype is the
reference.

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
(USB DFU and UART on the STM32H7).

## The first stage

`bootloader/first_stage/stm32h7_first_stage.c`, less than 1 KiB. It has no
variables, sets up no clocks, uses no interrupts and no library, and never
writes to flash. It checks the CRC-32 only: the signature is checked by the
running bootloader before a copy is ever tried, and whoever can write internal
flash could replace the first stage as well.

**It is frozen.** Boards keep the first stage they were built with. The layout
in `launchcore/first_stage.h`, the two copy addresses, the RAM address the
bootloader runs from and the hand-off address may not change for a board type
once boards are in use.

## Setting up a board

| What | Where |
| --- | --- |
| `LAUNCHCORE_BOOTLOADER_COPIES 1` | the configuration of the bootloader *and* the application |
| `LAUNCHCORE_FIRST_STAGE_HANDOFF` | 16 bytes of RAM that nothing else uses between the bootloader's start and a reset (H7: 0x20000080, behind the boot-info block) |
| `LAUNCHCORE_BOOTLOADER_RAM_BASE` | where the bootloader runs (H7: AXI SRAM, 0x24000000) |
| `LAUNCHCORE_BOOT_INFO_ENABLE 1` | the application learns from it which copy runs |
| bootloader linker script | `linker_bootloader_ram.ld` of the template |
| sources | add `bootloader/src/bootloader_copies.c` to both images |
| first stage | `launchcore_add_first_stage()` in `cmake/launchcore_stm32.cmake` |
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
flash.

One finding to keep in mind for other hand-offs through RAM: RAM with ECC holds
the last words written in a buffer, and a reset discards them. Read them back
before the reset; a barrier is not enough.
