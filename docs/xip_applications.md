# XIP Applications That Update Their Own Flash

An application that executes in place (XIP) from external NOR flash can still
receive A/B updates while it runs: the update library writes the inactive slot
on the same device. The catch is that most of these devices (the S26HL512T
HyperFlash on the H7 Prototype, most OSPI/QSPI NOR parts) have no
read-while-write banks. The moment the memory controller leaves memory-mapped
mode to send a program or erase command, every instruction fetch from the
device fails, including interrupt vectors and handlers. Three optional pieces
handle this. All are opt-in: a board lists the sources it wants, and none of
them is part of `launchcore_update_lib`.

| Piece | Files |
| --- | --- |
| Flash writer: RAM-resident program/erase with short critical sections, and a storage driver over it | `update_lib/include/launchcore/xip_flash_writer.h`, `update_lib/src/xip_flash_writer.c` |
| Cortex-M platform hooks (PRIMASK, DWT, D-cache) | `update_lib/src/xip_flash_writer_cortexm.c` |
| HyperBus device binding (`hb_flash_*` driver interface) | `update_lib/src/xip_flash_hyperbus.c` |
| `SystemInit` replacement for XIP applications | `update_lib/src/system_xip.c` |
| Disassembly isolation check | `tools/check_section_isolation.py` |
| CMake helpers | `cmake/launchcore_xip.cmake` |

## Flash writer

Every command sequence runs from RAM the CPU can fetch from (ITCM on
Cortex-M7) with interrupts masked:

- **Page program**: one critical section per page. The data is first copied
  to a stack buffer (the source may itself be in the flash), and the last
  ECC unit is padded with `0xFF`. A 512-byte HyperFlash page takes ~0.6 ms.
- **Sector erase** (~0.8 s for a 256 KiB HyperFlash sector) runs in slices.
  The erase is started and polled for at most one slice budget (default
  2 ms). If it is still running it is suspended, and the writer waits for the
  suspend to take effect (no time limit: the device bounds it, normally tens
  of microseconds). Then the device goes back to memory-mapped mode, interrupts
  are re-enabled, `launchcore_xip_yield()` runs, and the erase is resumed for
  the next slice. An erase that does not finish within the timeout (default
  12 s) fails and stays suspended. The device cannot start another erase
  while one is suspended, so treat that failure as fatal for the update.

Interrupts are therefore masked for at most one slice budget plus the suspend
latency, or for one page program.

```c
bool launchcore_xip_writer_init(const launchcore_xip_writer_config_t *config);
bool launchcore_xip_flash_available(void);
int  launchcore_xip_flash_erase_sector(uint32_t offset);            /* offsets relative to flash_base */
int  launchcore_xip_flash_program(uint32_t offset, const void *data, uint32_t len); /* <= one page */
int  launchcore_xip_flash_read(uint32_t offset, void *data, uint32_t len);
int  launchcore_xip_flash_enable_mmap(void);
extern const launchcore_storage_driver_t launchcore_xip_flash_storage_driver; /* absolute addresses */
const launchcore_xip_writer_stats_t *launchcore_xip_writer_stats(void);
```

`launchcore_xip_flash_storage_driver` erases every sector of a sector-aligned
range and splits writes at page boundaries. After an erase or a write it
invalidates the D-cache over the range, then checks the written data by
reading it back through the memory map. When `config.layout` is set, erases
and writes outside slot A/B are rejected (`LAUNCHCORE_STORAGE_ERR_RANGE`) and
`layout()` returns that layout.

Configuration (`launchcore_xip_writer_config_t`, with build-time defaults that
can be overridden by a compiler definition or `LAUNCHCORE_CONFIG_FILE`):

| Field / macro | Default | Meaning |
| --- | --- | --- |
| `flash_base`, `flash_size` | none | Memory-mapped window of the device (H7: `0x90000000`, 64 MiB) |
| `sector_bytes` | none | Erase unit (S26HL512T: 256 KiB) |
| `page_bytes` | none | Program bound, at most `LAUNCHCORE_XIP_MAX_PAGE_BYTES` (512) |
| `ecc_unit_bytes` | none | Writes are padded to this power of two (S26HL512T: 16) |
| `erase_slice_us` / `LAUNCHCORE_XIP_ERASE_SLICE_US` | 2000 | Longest single masked erase slice |
| `erase_timeout_ms` / `LAUNCHCORE_XIP_ERASE_TIMEOUT_MS` | 12000 | Total time allowed for one sector erase |
| `LAUNCHCORE_XIP_FASTCODE_SECTION` | `".itcm_text"` | Section of the RAM-resident code |
| `LAUNCHCORE_XIP_FASTCODE` | `section(...)`, `noinline` | Attribute for RAM-resident functions |

### Hooks

The RAM-resident code reaches the device and the CPU only through extern
functions with fixed names. It never uses function pointers, because an
indirect branch cannot be checked statically (see the isolation check below).
The hooks called with the flash unmapped must themselves be
`LAUNCHCORE_XIP_FASTCODE` and must not call into the flash:

| Hook | Provided by |
| --- | --- |
| `launchcore_xip_crit_enter()` / `_crit_exit(state)`: save PRIMASK, `cpsid i`, DSB/ISB; DSB/ISB, restore | `xip_flash_writer_cortexm.c` |
| `launchcore_xip_cycles()`: DWT `CYCCNT` | `xip_flash_writer_cortexm.c` |
| `launchcore_xip_dev_enter_mmap` / `_exit_mmap` / `_read_status` / `_clear_status` / `_wait_ready` / `_erase_start` / `_erase_suspend` / `_erase_resume` / `_program_page` | device binding (`xip_flash_hyperbus.c`, or your own) |

These run from ordinary code with interrupts enabled:

| Hook | Default |
| --- | --- |
| `launchcore_xip_cycle_counter_init()` | enables DWT `CYCCNT` (strong, Cortex-M file) |
| `launchcore_xip_cpu_hz()` | `SystemCoreClock`, read for every erase |
| `launchcore_xip_millis()` | weak, from accumulated DWT cycles; HAL applications override it with `HAL_GetTick()` |
| `launchcore_xip_dcache_invalidate(addr, len)` | weak, invalidate by 32-byte line when `SCB->CCR.DC` is set |
| `launchcore_xip_yield()` | weak, returns at once (bare metal) |

An RTOS application overrides the yield so the updating thread sleeps one tick
between erase slices. With ThreadX, as on the H7 Prototype:

```c
void launchcore_xip_yield(void)
{
    if (tx_thread_identify() != TX_NULL) tx_thread_sleep(1);
}
```

The device hooks use the HyperFlash status layout (`LAUNCHCORE_XIP_SR_DRB`,
`_ESSB`, `_ESB`, `_SLSB`, ...), and `launchcore_xip_status_t` has the same
numbering as the H7 driver's `hb_status_t`. `xip_flash_hyperbus.c` binds the
hooks to a driver with the `hb_flash_*` interface. It includes
`LAUNCHCORE_XIP_HYPERBUS_HEADER` (default `"launchcore/drivers/hyperbus.h"`, the driver in `bootloader/drivers/hyperbus/`) and checks at
compile time that the status codes and bits match. Compile the driver with its
`HB_FASTCODE` defined to the same section, for example
`HB_FASTCODE=__attribute__((section(".itcm_text"),noinline))`.

### Compiler flags

Compile the writer, the device binding and the driver with
`-fno-builtin -fno-tree-loop-distribute-patterns`, so that GCC never turns a
RAM-resident loop into a `memcpy`/`memset` call into the flash.
`launchcore_add_xip_flash_writer()` sets these flags on the files it adds.

## Isolation check

`tools/check_section_isolation.py` disassembles the linked ELF and fails if
any checked section can reach a forbidden range. It looks at direct branches
and calls, at linker veneers wherever they were placed, at PC-relative literal
loads (`-mlong-calls`, `ldr.w pc, [pc]` veneers), at literal-pool words and at
`movw`/`movt` pairs. It also rejects register-indirect branches, which cannot
be checked (`bx rN`, `blx rN`, `mov pc, rN`, `ldr pc, [rN]`,
`ldm rN, {.., pc}`). Function returns are allowed: `bx lr`, `pop {.., pc}`
(also printed `ldmia sp!, {.., pc}`) and `ldr.w pc, [sp], #4`, the
single-register `pop {pc}` encoding. Any other load of PC from the stack
(`[sp]` or `[sp, #n]` without writeback, pre-indexed, a post-increment other
than 4, `ldmdb`) is reported as an indirect branch. Each offender is reported with its symbol and address, and for a
veneer, the function that called it:

```text
app.elf: .itcm_text: __flash_side_veneer @ 0x000002b8: ldr.w pc, [pc]: veneer jump to 0x900009ec <flash_side> in forbidden range 0x90000000-0x9fffffff (called from itcm_bad+0x4)
```

```sh
python3 tools/check_section_isolation.py build/app.elf --section .itcm_text \
    --forbid 0x90000000-0x9FFFFFFF --require-symbol launchcore_xip_dev_program_page
```

Options: `--self-contained` requires every branch target to lie in the checked
sections; `--allow-symbol` and `--allow-literal` accept known data references;
`--allow-register-branches` relaxes the indirect-branch rule. Run it on every
build:

```cmake
include(${LAUNCHCORE_DIR}/cmake/launchcore_xip.cmake)
launchcore_add_xip_flash_writer(app.elf CORTEXM HYPERBUS)
launchcore_add_system_xip(app.elf)
launchcore_check_section_isolation(app.elf
  SECTIONS .itcm_text
  FORBID 0x90000000-0x9FFFFFFF
  REQUIRE_SYMBOLS hb_flash_program_page)
```

## SystemInit for XIP applications

A vendor `SystemInit()` (and `ExitRun0Mode()` on STM32H7) resets the clock
tree and supply configuration. In an application that the bootloader started,
the bootloader already owns both, and also the memory-controller state the
CPU is fetching through. `update_lib/src/system_xip.c` replaces it. It leaves
clocks alone and, in this order:

1. enables CP10/CP11 when the build uses the FPU;
2. copies the RAM-resident code (`__itcm_start`..`__itcm_end` from
   `__itcm_load`). Set `LAUNCHCORE_XIP_COPY_ITCM=0` to skip this when the
   writer is not used;
3. copies the fast functions and `.dtcm_data` (`docs/fast_functions.md`), if
   the linker script defines `__fast_text_*` and `__dtcm_data_*`;
4. zeroes `.dtcm_bss` and `.dma_buffer`;
5. zeroes `.ext_bss` if `launchcore_xip_external_ram_ready()` returns true
   (weak, default true; the H7 Prototype checks the bootloader mailbox's
   `HYPERRAM_OK` flag). It runs before `.data`/`.bss` exist;
6. sets `VTOR` to `__Vectors`, then DSB and ISB.

To keep the vendor `SystemCoreClock` and `SystemCoreClockUpdate()`, define
`LAUNCHCORE_XIP_CMSIS_SYSTEM_FILE` to the generated system file and exclude
that file from the target. It is compiled inside `system_xip.c` with its
`SystemInit`/`ExitRun0Mode` renamed out of the way, so regenerating the
project keeps working. An empty `ExitRun0Mode()` is then provided (or force
it with `LAUNCHCORE_XIP_EXIT_RUN0_MODE=1`). Without that file, the application
defines `SystemCoreClock` itself.

### What the application linker script must provide

Every symbol name can be changed with `LAUNCHCORE_XIP_SYM_*` (see the top of
`system_xip.c`). The optional regions are weak references, so a script that
leaves them out just skips that step. All bounds must be 4-byte aligned.

```ld
.isr_vector : { . = ALIGN(1024); __Vectors = .; KEEP(*(.isr_vector)) . = ALIGN(4); } >FLASH_SLOT
/* RAM-resident flash routines, copied by SystemInit. The 0x100 gap keeps
 * code off address 0. */
.itcm_text : { . = ALIGN(8); __itcm_start = .; . = . + 0x100;
               *(.itcm_text) *(.itcm_text*) . = ALIGN(8); __itcm_end = .; } >ITCM AT> FLASH_SLOT
__itcm_load = LOADADDR(.itcm_text);
/* optional */
.dtcm_bss (NOLOAD)   : { . = ALIGN(8);  __dtcm_bss_start = .;   *(.dtcm_bss*)   . = ALIGN(8);  __dtcm_bss_end = .; } >DTCM
.dma_buffer (NOLOAD) : { . = ALIGN(32); __dma_buffer_start = .; *(.dma_buffer*) . = ALIGN(32); __dma_buffer_end = .; } >SRAM12
.ext_bss (NOLOAD)    : { . = ALIGN(32); __ext_bss_start = .;    *(.ext_bss*)    . = ALIGN(32); __ext_bss_end = .; } >EXTRAM
```

The slot's vector table must meet the core's VTOR alignment (the H7
Prototype's script asserts 1 KiB).

## Putting it together with the update API

1. In `SystemInit` (`system_xip.c`), the RAM-resident code is copied to ITCM.
2. At start-up, once the bootloader's hand-off says the external flash was
   probed, adopt any protocol details the driver needs (the H7 Prototype copies
   byte order and latency from its mailbox into `g_hb_flash`). Then arm the
   writer:

   ```c
   static const launchcore_xip_writer_config_t xip = {
       .flash_base = 0x90000000u, .flash_size = 0x04000000u,
       .sector_bytes = 0x40000u, .page_bytes = 512u, .ecc_unit_bytes = 16u,
       .layout = &board_layout,          /* only slot A/B are writable */
   };
   launchcore_xip_writer_init(&xip);
   ```

3. Route the slot range of the board's storage driver to
   `launchcore_xip_flash_storage_driver`. Keep metadata and the persistent
   store on internal flash. A driver that only covers the XIP device can be
   registered directly with `launchcore_storage_set_driver()`.
4. Stream the update as usual from a thread:

   ```c
   launchcore_update_begin(&info);              /* erases the inactive slot */
   while (have_chunk) launchcore_update_write(chunk, len);
   launchcore_update_finish();                  /* validates by reading back through the map */
   ```

   `launchcore_update_begin()` erases the whole target slot. With eager
   erasing that costs one sector erase per sector (about 50 s for a 16 MiB
   HyperFlash slot), even though the slices keep the system responsive. The
   H7 Prototype wraps the writer in a lazy-erase layer: `erase()` erases the
   first sector immediately, so an interrupted update cannot leave a stale
   valid header, and only marks the rest. Each later write then erases a
   marked sector the first time it touches it.

Never write the running slot: `launchcore_update_begin()` already targets the
other one. Code still executing from the running slot keeps working, because
between critical sections the device is always back in memory-mapped mode.

## H7 Prototype mapping

| H7-Prototype | LaunchCore |
| --- | --- |
| `App/Src/hyperflash_app.c`: `crit_enter`/`crit_exit` | `launchcore_xip_crit_enter`/`_exit` (`xip_flash_writer_cortexm.c`) |
| `itcm_program`, `erase_slice`, `itcm_erase_first`, `itcm_erase_resume` | same names, static in `xip_flash_writer.c` |
| `hf_erase_sector`, `hf_program`, `hf_read`, `hf_enable_mmap`, `hf_available` | `launchcore_xip_flash_erase_sector`, `_program`, `_read`, `_enable_mmap`, `_available` |
| `ERASE_SLICE_US`, `ERASE_TIMEOUT_MS` | `LAUNCHCORE_XIP_ERASE_SLICE_US` (2000), `LAUNCHCORE_XIP_ERASE_TIMEOUT_MS` (12000) |
| `SUSPEND_WAIT_US` (unused there) | dropped: the suspend wait is unbounded, as on the H7 |
| `tx_thread_identify()`/`tx_thread_sleep(1)` | `launchcore_xip_yield()` override |
| `HAL_GetTick()` | `launchcore_xip_millis()` override |
| `hb_cycle_counter_init()` call in `hyperflash_app_init()` | `launchcore_xip_writer_init()` calls `launchcore_xip_cycle_counter_init()` |
| `g_hyperflash_stats` | `launchcore_xip_writer_stats()` |
| mailbox check in `hyperflash_app_init()` | stays in the board; call `launchcore_xip_writer_init()` when it passes |
| `Bootloader/storage_board.c` `external_write` page split, `dcache_invalidate`, read-back verify | `launchcore_xip_flash_storage_driver` |
| lazy erase bitmap in `storage_board.c` | generic lazy-erase routing (storage layer), not in the writer |
| `App/Src/system_xip.c` | `update_lib/src/system_xip.c` with `LAUNCHCORE_XIP_CMSIS_SYSTEM_FILE="../../Core/Src/system_stm32h7xx.c"` and a `launchcore_xip_external_ram_ready()` mailbox override |
| `tests/test_itcm_isolation.py` | `tools/check_section_isolation.py --section .itcm_text --forbid 0x90000000-0x9FFFFFFF --require-symbol hb_flash_program_page` (or `launchcore_check_section_isolation()`) |
| `HB_FASTCODE=...section(".itcm_text"),noinline` | `LAUNCHCORE_XIP_FASTCODE` (same default) |
