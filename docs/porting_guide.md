# Porting Guide

Create a concrete board port under `bootloader/boards`. Provide
`board_config.h`, `platform.c`, and a storage driver. For GNU ld builds,
`launchcore_generate_linker_scripts()` can generate the bootloader and
application scripts directly from the addresses in `board_config.h`; a
checked-in `linker_bootloader.ld` is only needed for custom section layouts or
other linker families.
Keep flash erase and write rules inside the storage driver and validate
stack/reset ranges before jumping to an application.

Compile `bootloader/src/storage.c` with the other core sources and register the
board driver with `launchcore_storage_set_driver()` before
`launchcore_storage_init()`. Firmware builds contain no mock storage: until a
driver is registered every storage call returns `LAUNCHCORE_STORAGE_ERR_INIT`.
The RAM mock lives in `bootloader/src/storage_mock.c` and is linked only by
LaunchCore's host build. Boards that carried their own `storage_dispatch.c` to
avoid the mock can delete it and compile `storage.c` instead (never both: they
define the same functions).

Boards whose storage spans several devices (internal flash plus external NOR,
QSPI/OSPI or HyperFlash) can compose one backend driver per device with the
optional routing driver in `bootloader/src/storage_route.c`. It can also check
erase-sector and program-unit geometry, refuse re-programming a flash word
without an erase, write-protect regions, and erase large slots lazily on first
write. See [storage.md](storage.md).

Set the persistent-data base, size, erase size, and write size in the storage
layout. `persistent_data_write_size` must match the flash programming unit and
be a power of two from 4 through 32 bytes; align `persistent_data_base` to both
the erase and write sizes. The region must contain two equal erase-aligned
banks. Linker scripts must name and exclude it from application and bootloader
sections. Verify the compiled map with
`python3 build.py memory-map --board <name>`.

For one full-size application, set `slot_b_size` to zero, make Slot A span the
available application region, and provide separate `app_staging`. If staging is
unavailable, connect the recovery streaming API to the board's serial, USB, CAN,
or network recovery transport.

For a byte link (UART, USB CDC, ST-Link VCP), compile
`bootloader/src/recovery_lcrp.c` and implement `launchcore_lcrp_port_t`
(read a byte with timeout, write bytes, millisecond clock, reset) instead of
writing a protocol; `tools/launchcore_recover.py` is the host side. See
`docs/recovery_protocol.md`.

For the two-region delta policy, keep both slot sizes nonzero, make Slot A the
complete executable region, set `slot_b_is_delta = true`, and set
`slot_erase_size` to the application flash erase unit. Slot B may be smaller
than Slot A but must fit each selected reversible patch. Do not include Slot B
in an application linker script; it contains compressed patch records, not an
image that the processor can execute.

For a new board, start from one of the built-in basic BSP templates in
`bootloader/bsp/templates`:

- `stm32g4_internal_basic`
- `stm32g4_external_basic`
- `stm32h5_internal_basic`
- `stm32h5_external_basic`
- `stm32h5_single_slot_external_stage`
- `stm32h7_internal_basic`
- `stm32h7_external_basic`
- `stm32u7_internal_basic`
- `stm32u7_external_basic`

Except for `stm32h7_external_basic`, these templates are intentionally not board examples. They are family/layout
starting points with placeholder flash drivers, conservative vector validation,
and linker memory regions that must be adjusted for the exact part number.

## Signatures (required decision)

Every 3.0 board chooses, explicitly, one of:

- **Signing bootloader** (default, flight hardware). Add the verifier and the
  public key(s):

  ```cmake
  include(${LC}/cmake/launchcore_crypto.cmake)
  target_sources(MyBootloader PRIVATE ${LAUNCHCORE_SIGNING_POLICY_SOURCE} ${LAUNCHCORE_SIGNING_AUTH_SOURCE})
  launchcore_enable_signing(TARGET MyBootloader KEYS ${CMAKE_SOURCE_DIR}/keys/seds-signing.pub)
  ```

  `launchcore_enable_signing()` adds `ed25519_verify.c` and a backend, the
  include path, `LAUNCHCORE_SIGNING=1` and a generated
  `launchcore_signing_public_keys()`. The team-wide key
  (`keys/seds-signing.pub`) is the default for every board. The application
  compiles `signing_policy.c` only (it never needs keys). Sign every image
  (`launchcore_sign.py image` or `mkimage.py --sign-key`) and bundle
  (`mkbundle.py --sign-key`); see [key_management.md](key_management.md).

  Backend: the default `monocypher` costs about 11.1 KiB of flash and 2 KiB
  of stack and verifies in milliseconds. For small bootloader regions pass
  `BACKEND compact` (TweetNaCl): about 6.1 KiB and 3 KiB of stack, but about
  0.6 s per verification on a 170 MHz Cortex-M4 (paid on every boot with
  `LAUNCHCORE_VERIFY_AT_BOOT`). STM32G4 boards with 16 KiB regions either
  grow the region to 24-32 KiB or use `compact`
  ([security_model.md](security_model.md#fitting-a-signing-bootloader-on-g4-boards)).

  Hardware: on parts with a HASH peripheral (STM32H730/H733/H735, STM32H5
  except H503, STM32U5) compile `sha256_stm32_hal.c` with the HAL HASH
  driver instead of `sha256.c`; LaunchCore's CMake does it automatically
  (`LAUNCHCORE_SHA256_BACKEND=auto`, or `launchcore_select_sha256_backend()`
  in a board's CMake) when the HAL is given. No STM32 PKA computes Ed25519,
  so signatures stay in software (see
  [security_model.md](security_model.md#hardware-crypto-per-part)).
- **No-sign bench bootloader**: compile every LaunchCore source of the
  bootloader *and* the application with `LAUNCHCORE_SIGNING=0` and call
  `launchcore_report_no_sign("<target>")` in CMake. It checks no signatures:
  signed flight releases and unsigned images (`mkimage.py --no-sign`) both
  run, so bench boards can use the release artifacts.

A signing build without a key table fails to link
(`launchcore_signing_public_keys` undefined) rather than accepting anything.

## Provisioning region

Give the layout a `provision_base`/`provision_size` in internal flash (whole
erase units, no overlap with any other region, writable by the bootloader
only) and, if the MCU has a unique id, implement
`launchcore_platform_device_uid()` (STM32: 96-bit UID at `UID_BASE`, for
example `0x1FFF7590` on G4, `0x08FFF800` on H5, `0x0BFA0700` on U5,
`0x1FF1E800` on H7; check the reference manual). Compile `provision.c` into
bootloader and application and `provision_install.c` into the bootloader.
Details: [provisioning.md](provisioning.md).

## STM32H735 boards

The H7-Prototype and the new RF board use the STM32H735 (device id `0x483`,
1 MiB internal flash in eight 128 KiB sectors, 32-byte flash word, HASH and
CRYP, no PKA, 96-bit UID at `0x1FF1E800`).

- With OCTOSPI HyperFlash/HyperRAM (or another external NOR) for the slots,
  start from `stm32h7_external_basic`: its defaults are the H735 Prototype's,
  including the provisioning record in sector 6 and the UID hook; the flash
  profile is `examples/flash_profiles/stm32h7_hyperflash.flash.json`.
- Internal flash only: 1 MiB is tight with 128 KiB sectors. A layout that
  keeps A/B slots: sector 0 bootloader, 1-2 metadata copies, 3 provisioning
  record, 4-5 slot A (256 KiB), 6-7 slot B (256 KiB), and no persistent
  store (it needs two more erase-aligned sectors); or a single 512 KiB slot
  A with the persistent store in sectors 6-7. `stm32h7_internal_basic` is a
  2 MiB H743-style starting point; copy its storage file and adjust the
  layout, and use `drivers/stm32h7/stm32h7_flash_storage.c` for the real
  flash backend.
- Either way: build with the HAL to get the HASH peripheral, set
  `"device_id": "0x483"` in the flash profile, and use the 32-byte write
  unit for metadata and provisioning (`LAUNCHCORE_PROVISION_WRITE_ALIGN` 32
  is the default).

## Flashing boards with external memory

Factory flashing through the bootloader ([flashing.md](flashing.md)) works the
same for internal and external slots. For a board whose slots are in
QSPI/OCTOSPI NOR or HyperFlash (and whose RAM may be external too):

1. Keep the bootloader, metadata, persistent store and provisioning record in
   internal flash; put the slots behind a backend driver for the external
   chip and compose them with `storage_route.c` (copy the route table of
   `stm32h7_external_basic/storage_external_flash.c`). Give the external route
   its sector size and program unit, `LAZY_ERASE`, `NO_REPROGRAM`,
   `PARTIAL_UNIT` and `MEMORY_MAPPED`, and writable windows for the two slots
   only.
2. Initialise external RAM in `platform_external_ram_init()` and the flash
   controller in `platform_external_flash_init()`, in indirect mode. The
   core switches to memory-mapped mode only right before jumping to an XIP
   image; recovery erase/program/verify all run in indirect mode from the
   internal-flash bootloader.
3. Set `LAUNCHCORE_LCRP_WRITE_ALIGN` to the external program unit (16 for
   HyperFlash ECC, 1-256 for most QSPI NOR page programs; the host sends
   multiples of 16) and serve LCRP on a UART/USB link.
4. Package slot images for their execution addresses (`mkimage.py --slot-base
   0x9xxx_xxxx --xip`), sign them, and write a flash profile with
   `slot_a_base` set to the external address. The programmer only ever writes
   the internal bootloader; no external loader is needed.
5. Test with the route mocks: `tests/unit/test_lcrp_external_flash.c` shows
   the checks (slot base refused before any write, lazy erase, signature over
   the external slot, provisioning to internal flash).

## Optional drivers

`bootloader/drivers` holds opt-in drivers that a board lists explicitly next to
the core sources (nothing is compiled otherwise):

- `hyperbus/` HyperFlash/HyperRAM protocol over `hb_port_*` hooks, and a
  blocking HyperFlash storage backend;
- `stm32h7/` STM32H7 OCTOSPI port, internal-flash storage backend, single-bank
  bootloader self-update, optional HAL clock setup;
- `cortex_m/` DWT millisecond tick and Cortex-M7 cache/MPU teardown;
- `common/` portable self-update sequencing.

Headers are under `launchcore/drivers/`. The storage backends are plain
`launchcore_storage_driver_t` objects that a board composes by address range.
`docs/stm32h7_hyperbus.md` describes them and what stays board specific.

## Generated GNU linker scripts

Include `cmake/launchcore_stm32.cmake` and call:

```cmake
launchcore_generate_linker_scripts(
  BSP_CONFIG "${CMAKE_SOURCE_DIR}/Bootloader/board_config.h"
  LAYOUT_PREFIX BOARD
  OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/launchcore-linker"
  OUT_BOOTLOADER_SCRIPT LAUNCHCORE_BOOTLOADER_LINKER
  OUT_APPLICATION_SCRIPT LAUNCHCORE_APPLICATION_LINKER)
```

The configuration must define the internal flash/SRAM base and size,
bootloader size, and `${LAYOUT_PREFIX}_SLOT_A_BASE`, `_SLOT_A_SIZE`, and
`_VECTOR_TABLE`. The generated memory regions are named `BOOTLOADER_FLASH`,
`BOOTLOADER_RAM`, `FIRMWARE_FLASH`, and `FIRMWARE_RAM`, so GNU ld's
`--print-memory-usage` output identifies each image.

### Per-slot application scripts with several RAM regions

Execute-in-place and internal-flash applications run where they were linked,
and the bootloader refuses an image whose `slot_base_addr` is not the slot it
occupies. A board that boots from both slots therefore links the application
once per slot. `launchcore_generate_slot_linker_scripts()` writes one script per
slot from `cmake/linker_application_slot.ld.in`, with any number of named RAM
regions. The H7-Prototype layout (HyperFlash XIP slots, 0x400 header) is:

```cmake
launchcore_generate_slot_linker_scripts(
  BSP_CONFIG "${CMAKE_SOURCE_DIR}/Bootloader/board_config.h"
  LAYOUT_PREFIX BOARD
  OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/linker"
  SLOTS A B
  CPU cortex-m7
  REGIONS "ITCM:rwx:0x00000000:64K" "DTCM:rw:0x20000000:128K"
          "AXI:rw:0x24000000:320K" "SRAM12:rw:0x30000000:32K"
          "HYPERRAM:rw:0x70000000:64M"
  DATA_REGION AXI STACK_REGION DTCM
  ITCM_REGION ITCM ITCM_RESERVE 0x100 DTCM_REGION DTCM
  DMA_REGION SRAM12 EXT_RAM_REGION HYPERRAM
  BOOT_INFO_REGION DTCM
  HEAP_SIZE 0 STACK_SIZE 0x4000
  SECTIONS_INCLUDE "${CMAKE_SOURCE_DIR}/cmake/linker/h7_extra_sections.ld"
  OUT_APPLICATION_SCRIPTS H7_APP_LINKER)   # also sets H7_APP_LINKER_A/_B
target_link_options(app_slot_a PRIVATE -T "${H7_APP_LINKER_A}")
target_link_options(app_slot_b PRIVATE -T "${H7_APP_LINKER_B}")
```

Slot `<S>` comes from `<prefix>_SLOT_<S>_BASE` and `_SLOT_<S>_SIZE`. The header
size (the vector table's offset in the slot) is `HEADER_SIZE`, else
`<prefix>_IMAGE_HEADER_BYTES`, else `<prefix>_VECTOR_TABLE - <prefix>_SLOT_A_BASE`,
else the larger of 0x200 and what `VECTOR_COUNT` needs, else the CPU default
from `launchcore_get_default_image_header_size()` (0x400 for `cortex-m7` and
`cortex-m33`, so STM32H7, STM32H5 and STM32U5 get 0x400; 0x200 otherwise, which
fits STM32G4's 118 entries). Any `<prefix>_VECTOR_TABLE` (slot A) or
`<prefix>_SLOT_<S>_VECTOR_TABLE` the BSP defines must agree with it, and the
vector table must meet `VECTOR_ALIGNMENT` (default: what `VECTOR_COUNT` needs,
else the CPU's header size); a misaligned table fails the configure step.
`VECTOR_COUNT` is the part's vector-table length (16 + interrupts), e.g. 149
for an STM32H523 or 142 for an STM32U585.
Without `REGIONS` the single region `FIRMWARE_RAM` covers
`LAUNCHCORE_INTERNAL_SRAM_BASE/SIZE`. `OUT_HEADER_SIZE` and `OUT_VECTOR_TABLES`
return the values to pass to `tools/mkimage.py`; `OUT_BOOTLOADER_SCRIPT` also
generates the bootloader script with its SRAM kept clear of the boot-info
block. Placement of each optional section, and what happens when its region is
not given, is listed in `docs/memory_maps.md`. `SECTIONS_INCLUDE` files are
pulled into `SECTIONS` with `INCLUDE` for board-only output sections (H7's
`.ext_heap` and `.capture_ring`); add them to the target's `LINK_DEPENDS`.

`launchcore_generate_linker_scripts()` also accepts `CPU` and `VECTOR_COUNT`,
which only change the default `VECTOR_ALIGNMENT` (from `VECTOR_COUNT`, else
0x400 for `cortex-m7`/`cortex-m33`); its outputs are otherwise unchanged.

Package each slot's image with `tools/mkimage.py`, passing the linked ELF so
the vector check uses the table's exact size:

```cmake
add_custom_command(TARGET app POST_BUILD
  COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:app> app.bin
  COMMAND ${Python3_EXECUTABLE} ${LAUNCHCORE_DIR}/tools/mkimage.py
          --input app.bin --output app.launchcore.img --elf $<TARGET_FILE:app>
          --slot-base ${SLOT_BASE} --vector-table ${VECTOR_TABLE}
          --header-size ${HEADER} --version ${APP_VERSION} --xip
  VERBATIM)
```

A misaligned vector table fails the build by default (`--check-vectors error`);
see [image_format.md](image_format.md#the-vector-check-in-mkimagepy).

`launchcore_add_memory_report()` adds a post-link report with Bootloader,
Firmware, and Peak image RAM rows followed by separately labeled Bootloader,
Firmware, and Total flash rows. Values retain exact bytes and also include
readable KiB/MiB units. Binary sizes are used for flash so the combined figure
matches what is emitted for installation; ELF initialized-data and BSS sizes
are used for RAM.
Bootloader and firmware RAM are not added because the images execute at
different times and reuse the same SRAM. The BSP-generated SRAM capacity is
used automatically; ports that provide custom linker scripts must pass
`RAM_CAPACITY` explicitly.

LaunchCore intentionally does not add `--specs=nosys.specs`. The bootloader no
longer depends on hosted I/O, and adding that spec causes recent GNU Arm
toolchains to emit `_close`, `_read`, `_write`, and `_lseek` warnings even when
those functions are discarded.

## Build-time configuration

`launchcore/config.h` holds every build-time option with an `#ifndef` default.
Override an option with a compiler definition on all LaunchCore sources, or set
`LAUNCHCORE_CONFIG_FILE` to a board header that `config.h` includes before its
defaults:

```cmake
target_compile_definitions(my_bootloader PRIVATE
  LAUNCHCORE_CONFIG_FILE="board_launchcore_config.h")
```

Do not put a modified copy of `launchcore/config.h` earlier on the include
path: it silently drops options added upstream.

| Macro | Default | Meaning |
| --- | --- | --- |
| `LAUNCHCORE_BOOTLOADER_VERSION` | `1u` | Version of this bootloader build; bundles with a newer bootloader version are installed. Raise it with every bootloader release. |
| `LAUNCHCORE_DEFAULT_MAX_BOOT_ATTEMPTS` | `3u` | Boot attempts a pending image gets before it is rejected. |
| `LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS` | `256u` | Sectors all lazy-erase routes of the routing driver may hold together (two RAM bits each, only when `storage_route.c` is compiled). See [storage.md](storage.md). |
| `LAUNCHCORE_VALIDATE_CHUNK_SIZE` (`image.h`) | `256u` | Stack buffer used for chunked CRC32/SHA-256 validation and copies. |
| `LAUNCHCORE_RECOVERY_LCRP` and `LAUNCHCORE_LCRP_*` (`recovery_lcrp.h`) | see `docs/recovery_protocol.md` | Opt-in LCRP recovery protocol: listen window, write alignment, frame timeout. |
| `LAUNCHCORE_SHA256_STM32_HAL_TIMEOUT_MS` | `1000u` | HAL timeout for the optional STM32 HASH SHA-256 backend. |
| `LAUNCHCORE_SHA256_BOARD_LOCK_COMPAT` | `0` | `1`: the default SHA-256 lock hooks forward to `board_sha256_lock/unlock` (H7-Prototype names). |
| `LAUNCHCORE_SIGNING` | `1` | `1`: Ed25519 signing bootloader (needs `ed25519_verify.c`, Monocypher and a key table); `0`: no-sign bench build. Same value in bootloader and application. See [security_model.md](security_model.md). |
| `LAUNCHCORE_SIGNING_MAX_KEYS` | `4u` | Most built-in public keys used. |
| `LAUNCHCORE_VERIFY_AT_BOOT` | `LAUNCHCORE_SIGNING` | Full CRC32 + SHA-256 + signature check of the slot about to boot on every boot, with fallback to the other slot. |
| `LAUNCHCORE_PROVISION_MAX_SIZE` | `1024u` | Largest provisioning blob ([provisioning.md](provisioning.md)). |
| `LAUNCHCORE_BOOT_INFO_ENABLE` | `0` | Write the boot-info block before the jump (`docs/boot_info.md`); needs `bootloader/src/boot_info.c`. |
| `LAUNCHCORE_BOOT_INFO_PLATFORM_HOOK` | `0` | Call `platform_boot_info_fill()` to add external-memory status and board data. |
| `LAUNCHCORE_BOOT_INFO_REGION_SIZE` | `128u` | Bytes reserved for the block; match the linker generator's `BOOT_INFO_SIZE`. |
| `LAUNCHCORE_BOOT_INFO_ADDR` | unset | Fixed block address; unset uses the linker symbol `__launchcore_boot_info_start`. |

Use the same values in the bootloader and the application build, since both
read and write the shared metadata.

## Hardware SHA-256 (STM32 HASH peripheral)

`bootloader/src/sha256_stm32_hal.c` implements the `launchcore_sha256_*` API on
the STM32 HASH peripheral through the ST HAL. It replaces `sha256.c`; never link
both. Digests are identical to the software backend.

- **LaunchCore CMake:** `-DLAUNCHCORE_SHA256_BACKEND=stm32_hal` with
  `LAUNCHCORE_STM32_HAL_INCLUDE_DIRS` (HAL, CMSIS device/core, and the directory
  holding `stm32xxxx_hal_conf.h`), `LAUNCHCORE_STM32_HAL_DEFINITIONS` (e.g.
  `STM32H563xx;USE_HAL_DRIVER`) and `LAUNCHCORE_STM32_HAL_SOURCES` (the HAL
  HASH driver and what it needs). The default is `software`.
- **Board CMake that lists core sources:** swap `sha256.c` for
  `${sedslaunchcore_SOURCE_DIR}/bootloader/src/sha256_stm32_hal.c`. Boards with
  the `LAUNCHCORE_HARDWARE_SHA256_SOURCE` hook set it to that path (or to
  `LAUNCHCORE_SHA256_STM32_HAL_SOURCE`, defined by
  `cmake/launchcore_crypto.cmake`, which `cmake/launchcore_stm32.cmake`
  includes). Also compile `stm32xxxx_hal_hash.c` (and `stm32xxxx_hal_hash_ex.c`
  on U5/H7).

The HAL header is found by family (`stm32h5xx_hal.h`, `stm32u5xx_hal.h`,
`stm32h7xx_hal.h`, `stm32h7rsxx_hal.h`) together with its `_hal_hash.h`, so
`HAL_HASH_MODULE_ENABLED` is not required; define `LAUNCHCORE_STM32_HAL_HEADER`
(and `LAUNCHCORE_STM32_HAL_HASH_HEADER`) for other families. The HAL API is
chosen from the HAL's own macros: `HASH_BYTE_SWAP` means the current API
(STM32H5: `HAL_HASH_Accumulate`/`AccumulateLast`, `Instance = HASH`,
`HASH_ALGOSELECTION_SHA256`), `HASH_DATATYPE_8B` the legacy one (STM32U5/H7:
`HAL_HASHEx_SHA256_Accmlt`/`Accmlt_End`). Force it with
`LAUNCHCORE_SHA256_STM32_HAL_API=1` (legacy) or `2` (current).

The backend enables the HASH clock itself in `launchcore_sha256_init()` and does
not define `HAL_HASH_MspInit`, so it cannot collide with a CubeMX-generated
one. It calls `HAL_HASH_DeInit` in every `launchcore_sha256_final()`. Any HAL
error, NULL context, or NULL data makes final return `false` (and write an
all-zero digest); every LaunchCore caller treats `false` as a validation
failure, and headers declaring an all-zero hash are refused outright.

**Thread safety.** There is one peripheral and one static HAL handle, so one
digest at a time, and the peripheral context is not saved between digests.
`launchcore_sha256_lock()` is called at the start of `launchcore_sha256_init()`
and `launchcore_sha256_unlock()` at the end of `launchcore_sha256_final()`,
on every path including HAL failures. Both are weak no-ops; an RTOS
application that hashes from more than one thread overrides them with a mutex
(make them no-ops before the scheduler starts and in interrupt context). Rules:
always pair each init with exactly one final on the same thread, and never
start a second digest before finishing the first. LaunchCore's own callers
call final on their error paths too. (Ed25519 verification uses Monocypher's
own SHA-512 and never holds the SHA-256 lock.) The H7-Prototype names
`board_sha256_lock/unlock` are kept with `LAUNCHCORE_SHA256_BOARD_LOCK_COMPAT=1`;
new ports should override the `launchcore_` names.
## XIP applications that program their own flash

An application that executes in place from external NOR without
read-while-write banks needs RAM-resident flash routines to write its inactive
slot. Add `update_lib/src/xip_flash_writer.c` with the Cortex-M hooks
(`xip_flash_writer_cortexm.c`) and a device binding (`xip_flash_hyperbus.c`
for an `hb_flash_*` HyperBus driver). Optionally replace the vendor
`SystemInit` with `update_lib/src/system_xip.c`, and gate every link with
`tools/check_section_isolation.py`. `cmake/launchcore_xip.cmake` wraps all
three. [XIP applications](xip_applications.md) describes the hooks, the
build-time options (`LAUNCHCORE_XIP_*`, which can also be set from
`LAUNCHCORE_CONFIG_FILE`) and what the application linker script must
provide.
