# Memory Maps

The external-flash example uses internal flash for the bootloader and QSPI NOR
for Slot A, Slot B, assets, and redundant metadata. The internal-flash example
uses internal flash for all regions when capacity permits.

## STM32H7 + HyperBus (stm32h7_external_basic)

| Region | Address | Size | Device |
| --- | --- | --- | --- |
| bootloader | 0x08000000 | 128 KiB | internal sector 0 |
| metadata copy 0 | 0x08020000 | 128 KiB | internal sector 1 |
| metadata copy 1 | 0x08040000 | 128 KiB | internal sector 2 |
| persistent store | 0x08060000 | 256 KiB | internal sectors 3-4 |
| bootloader staging | 0x080A0000 | 128 KiB | internal sector 5 |
| reserved | 0x080C0000 | 256 KiB | internal sectors 6-7 |
| guard | 0x90000000 | 256 KiB | HyperFlash (never written) |
| slot A | 0x90040000 | 16 MiB | HyperFlash, vector table at +0x400 |
| slot B | 0x91040000 | 16 MiB | HyperFlash, vector table at +0x400 |
| HyperRAM | 0x70000000 | 64 MiB | memory mapped by the bootloader |

With `LAUNCHCORE_BOOTLOADER_COPIES` sector 0 holds the first stage, sector 5
bootloader copy A and sector 7 copy B ([two_bootloader_copies.md](two_bootloader_copies.md)).

Both slots execute in place and are linked per slot. The 0x400 header keeps the
vector table aligned for a Cortex-M7 with more than 128 vectors. Metadata and
the persistent store stay in internal flash so the running application never
programs the HyperFlash it executes from, except the inactive slot.

## Capacity modes

Conventional A/B requires both slots to hold a complete packaged application.
Boards with similar releases can instead designate Slot B as a compressed
reversible-delta region. Slot A then spans the contiguous executable capacity;
Slot B needs to hold only the effective patch. This is opportunistic: arbitrary
firmware pairs can differ too much to fit, so packaging must compare the
compressed patch with full-image alternatives for every release.

Set `slot_b_is_delta = true` and set `slot_erase_size` to the physical erase
unit. Slot A and Slot B must not overlap each other, metadata, the bootloader,
or persistent data. The printed map labels Slot B as `compressed delta slot` so
it is not mistaken for an executable region.

Boards that need nearly all internal application flash for one image should use
a single internal application region with external staging storage. The update
is streamed to staging, validated there by the bootloader, and copied into the
internal region in erase-sized chunks. The staged copy must remain intact until
installation and first-boot confirmation are complete so interrupted installs
can resume or recover. LaunchCore selects this policy when `slot_b_size` is zero
and `app_staging_size` is nonzero. The
`stm32h5_single_slot_external_stage` template is a reference layout.

Internal-flash-only boards can use nearly the full application region through
`launchcore_recovery_install_begin/write/finish`. The bootloader is running
while this API overwrites the application, so no second full image is required.
This preserves persistent data but cannot automatically roll back to the
overwritten application. Delta packages can reduce typical transfer and scratch
requirements, but cannot guarantee that arbitrary firmware pairs fit. An
ineffective delta must use a full-image staging or recovery path supported by
that board.

## Application RAM regions and sections

`launchcore_generate_slot_linker_scripts()` (see `docs/porting_guide.md`)
links the application for each slot: `FIRMWARE_FLASH` starts at the slot's
vector table (slot base + image header) and every loadable byte, including the
initial images of ITCM code and DTCM data, has its load address inside the
slot. RAM sections go to named regions:

| Output section | Input sections | Region argument | Without the region |
| --- | --- | --- | --- |
| `.isr_vector`, `.text`, `.rodata`, arrays | usual | slot | - |
| `.itcm_text` | `.itcm_text*` | `ITCM_REGION` (+ `ITCM_RESERVE` bytes at its start) | folded into `.text` |
| `.fast_text` | `.fast_text*`, `FAST_OBJECTS`, `FAST_FUNCTIONS` | `ITCM_REGION` | folded into `.text` |
| `.flash_text` | `.flash_text*`, `FLASH_OBJECTS` | `FLASH_CODE_REGION` | folded into `.text` |
| `.data`, `.tdata`, `.tbss`, `.bss`, heap | usual, `.RamFunc*` | `DATA_REGION` | required with several regions |
| `.dtcm_data` | `.dtcm`, `.dtcm.*`, `.dtcm_data*` | `DTCM_REGION` | folded into `.data` |
| `.dtcm_bss` (NOLOAD) | `.dtcm_bss*` | `DTCM_REGION` | folded into `.bss` |
| `.dma_nocache` (NOLOAD) | `.dma_nocache*`, `.dma_buffer*` | `DMA_REGION` | link fails if not empty |
| `.ext_ram` (NOLOAD) | `.ext_ram*`, `.ext_bss*` | `EXT_RAM_REGION` | link fails if not empty |
| `._msp_stack` (NOLOAD) | reservation | `STACK_REGION` | stack shares `DATA_REGION` |
| `.launchcore_boot_info` (NOLOAD) | reservation | `BOOT_INFO_REGION` / `BOOT_INFO_ADDRESS` | not emitted |

The macros of `launchcore/fast.h` use `.fast_text`, `.flash_text`, `.dtcm_data`
and `.dtcm_bss` (`docs/fast_functions.md`).

Startup code copies `__itcm_load` to `__itcm_start..__itcm_end`,
`__fast_text_load` to `__fast_text_start..__fast_text_end` and
`__dtcm_data_load` to `__dtcm_data_start..__dtcm_data_end`, zeroes
`__dtcm_bss_start..__dtcm_bss_end` and `__dma_nocache_start..__dma_nocache_end`,
and zeroes `__ext_ram_start..__ext_ram_end` only once the external RAM is known
to work. H7-Prototype's names `__dma_buffer_*` and `__ext_bss_*` are provided
as aliases, and `__Vectors` marks the vector table. `_estack` is the top of
`STACK_REGION`. The DMA region must be mapped non-cacheable by the MPU.

The boot-info block (`docs/boot_info.md`) is carved out of the first or last
`BOOT_INFO_SIZE` bytes (default 128) of its region into a separate
`LAUNCHCORE_BOOT_INFO` memory region, so nothing else in the application can
overlap it; the H7 default is the first 128 bytes of DTCM at 0x20000000. When
the block sits at the start or end of the internal SRAM, the generated
bootloader script shrinks `BOOTLOADER_RAM` by the same amount; a block in the
middle of the bootloader's SRAM is refused.

## Persistent application data

Persistent variables must occupy a dedicated flash partition outside the
bootloader, application slots, metadata copies, and staging regions. Board
linker scripts must exclude that partition, and storage drivers must ensure no
application or bootloader update erase operation overlaps it.

LaunchCore provides a power-loss-safe two-bank journal with record CRCs and
sequence numbers. See `docs/persistent_store.md`.

Print the exact compiled allocation for a board with:

```sh
python3 build.py memory-map --board stm32h5_single_slot_external_stage
```

The report and built-in linker scripts include bootloader, applications,
metadata, persistent store, and staging regions.
