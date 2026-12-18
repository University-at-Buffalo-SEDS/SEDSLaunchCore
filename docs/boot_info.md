# Boot-Info Handoff

The bootloader can hand the application a small, versioned record of what it
did and found: which slot it booted and why, the image's version, whether the
external memories came up, and board-specific parameters it probed. The record
lives in a no-init RAM block that both images agree on. It is opt-in and costs
nothing when `LAUNCHCORE_BOOT_INFO_ENABLE` is 0 (the default).

## Layout (version 1.1, 104 bytes)

`launchcore_boot_info_t` in `launchcore/boot_info.h`, little-endian, natural
alignment:

| Offset | Field | Meaning |
| --- | --- | --- |
| 0 | `magic` | `0x4942434C` ("LCBI" in memory) |
| 4 | `version_major` | 1; a reader rejects any other major version |
| 5 | `version_minor` | 1 (1.0 bootloaders write 0); later minors only append fields |
| 6 | `size` | bytes written, all covered by `crc32` |
| 8 | `crc32` | `launchcore_crc32` of `[0, size)` with this field taken as zero |
| 12 | `bootloader_version` | `LAUNCHCORE_BOOTLOADER_VERSION` |
| 16 | `reset_reason` | `platform_get_reset_reason()` |
| 20 | `booted_slot` | `launchcore_slot_id_t` the bootloader jumped to |
| 21 | `boot_flags` | `TRIAL` (pending image on a counted boot), `CONFIRMED`, `XIP`; with two bootloader copies also `TWO_COPIES` (bit 3), `COPY_B` (bit 4, copy B runs), `COPY_TRIAL` (bit 5). Older bootloaders write 0 there |
| 22 | `boot_attempts` | metadata `boot_attempts`, this boot included |
| 23 | `max_boot_attempts` | metadata `max_boot_attempts` |
| 24 | `image_version` | `launchcore_image_packed_version()` of the booted image |
| 28 | `slot_base_addr` | image header `slot_base_addr` |
| 32 | `vector_table_addr` | image header `vector_table_addr` |
| 36 | `ext_mem_flags` | bit 0 `EXT_RAM_OK`, bit 1 `EXT_FLASH_OK`; bits 16-31 board-defined |
| 40 | `board_tag` | identifies the layout of `board_data`; 0 = unused |
| 44 | `board_data[32]` | board-specific bytes |
| 76 | `reserved[5]` | zero |
| 96 | `thermal_temp_dc` | 1.1: last chip temperature in tenths of a degree C; `INT16_MIN` = unreadable |
| 98 | `thermal_max_dc` | 1.1: hottest reading in the bootloader; `INT16_MIN` = none |
| 100 | `thermal_step` | 1.1: thermal step when the bootloader finished (it jumps at full speed) |
| 101 | `thermal_steps` | 1.1: steps of the bootloader's model; 0 = not reported |
| 102 | `thermal_flags` | 1.1: `LAUNCHCORE_THERMAL_FLAG_*`: bit 0 `ACTIVE`, 1 `SLOWED`, 2 `AFTER_SHUTDOWN`, 3 `UNREADABLE`, 4 `HOT` (`docs/thermal.md`) |
| 103 | `thermal_reserved` | zero |

A bootloader publishes 1.1 (minor version 1, 104 bytes) only with
`LAUNCHCORE_BOOT_INFO_THERMAL_FIELDS=1` (default: `LAUNCHCORE_THERMAL`) and a
reservation of at least 104 bytes; otherwise it publishes the 1.0 block
(minor version 0, 96 bytes), as 3.2.0 did.

The 1.1 fields are present when
`launchcore_boot_info_has_field(&info, LAUNCHCORE_BOOT_INFO_SIZE_V1_1)`, and
mean something when `thermal_flags` has `ACTIVE` (a bootloader built with
`LAUNCHCORE_THERMAL=1`). A bootloader without thermal protection writes
`INT16_MIN` temperatures and zero flags. A reservation of only 96 bytes gets
the 1.0 part (`size` 96).

### Compatibility rules

- A reader accepts a block with the same major version and
  `96 <= size <= capacity` whose CRC matches. A newer minor version may append
  fields after `reserved`; older readers ignore them (they are still covered
  by the CRC), so the bootloader can be updated without rebuilding the
  application.
- A field added in minor version N is present only when
  `launchcore_boot_info_has_field(&info, offsetof(field) + sizeof(field))`.
- Incompatible changes bump the major version, and old readers then reject
  the block instead of misreading it.
- Keep the reservation (`LAUNCHCORE_BOOT_INFO_REGION_SIZE`, default 128 bytes)
  larger than the struct so future minors fit without moving anything.

## Location

The block is reserved by the application linker script and is never loaded or
zeroed by either image's startup code:

- `launchcore_generate_slot_linker_scripts(... BOOT_INFO_REGION <region>)`
  carves the first `BOOT_INFO_SIZE` (default 128) bytes of that region into a
  `LAUNCHCORE_BOOT_INFO` memory region and defines
  `__launchcore_boot_info_start`/`_end`/`_size`. `BOOT_INFO_ADDRESS` may instead
  put it at the last bytes of a region. See `docs/memory_maps.md`.
- The bootloader must not use that RAM. The generator's
  `OUT_BOOTLOADER_SCRIPT` shrinks `BOOTLOADER_RAM` when the block sits at the
  start or end of the internal SRAM; a bootloader with its own script must
  exclude it (H7-Prototype's bootloader never touches DTCM).
- Code reaches it through `LAUNCHCORE_BOOT_INFO_LOCATION`: the linker symbol,
  or the fixed address `LAUNCHCORE_BOOT_INFO_ADDR` when the board defines it
  (useful for a bootloader whose script does not define the symbol).

The H7 default is the first 128 bytes of DTCM, `0x20000000`, the location of
H7-Prototype's former mailbox.

## Writing (bootloader)

Compile `bootloader/src/boot_info.c` with the core sources and set:

```c
/* board_launchcore_config.h (LAUNCHCORE_CONFIG_FILE) */
#define LAUNCHCORE_BOOT_INFO_ENABLE 1
#define LAUNCHCORE_BOOT_INFO_PLATFORM_HOOK 1   /* optional */
#define LAUNCHCORE_BOOT_INFO_ADDR 0x20000000u  /* optional */
```

`main.c` then calls `launchcore_boot_info_publish()` after the slot has passed
its checks, after the boot attempt has been committed and memory mapping
enabled, immediately before `launchcore_jump_to_image()`. It fills the boot
fields from the metadata and the image header, records the reset reason,
calls `platform_boot_info_fill()` when the hook is enabled, computes the CRC and
copies the block. `platform_deinit_before_jump()` runs afterwards, so a board
with a data cache must clean it there (H7: `SCB_DisableDCache()`); DTCM is not
cached. Boards that write the block themselves can use
`launchcore_boot_info_init()`, `_set_boot()`, `_set_board_data()` and
`_write()` directly.

## Reading (application)

Compile `update_lib/src/boot_info_read.c` (and `bootloader/src/crc32.c`).

```c
launchcore_boot_info_t info;
if (launchcore_boot_info_read(&info) == LAUNCHCORE_BOOT_INFO_OK &&
    (info.ext_mem_flags & LAUNCHCORE_BOOT_INFO_EXT_RAM_OK) != 0u) {
    /* zero .ext_ram, start the external heap */
}
```

`launchcore_boot_info_parse(src, capacity, &info)` validates an arbitrary
buffer. Both return `LAUNCHCORE_BOOT_INFO_ERR_MAGIC` for cold or foreign RAM
(for example after a debugger load that bypassed the bootloader),
`_ERR_VERSION`, `_ERR_SIZE` or `_ERR_CRC`; the application must treat any error
as "nothing known" and fall back to safe defaults. Read the block early, before
anything could reuse the RAM, and copy it if it is needed later.

## Mapping H7-Prototype's mailbox

`Bootloader/board_platform.h` `board_boot_mailbox_t` (64 bytes at `0x20000000`,
private checksum) maps as follows:

| Mailbox field | Boot-info field |
| --- | --- |
| `magic` (`"H7BP"`), `checksum` | `magic`, `version_*`, `size`, `crc32` |
| `flags & BOARD_BOOT_FLAG_HYPERRAM_OK` | `ext_mem_flags & LAUNCHCORE_BOOT_INFO_EXT_RAM_OK` |
| `flags & BOARD_BOOT_FLAG_HYPERFLASH_OK` | `ext_mem_flags & LAUNCHCORE_BOOT_INFO_EXT_FLASH_OK` |
| `reset_reason` | `reset_reason` |
| `bootloader_version` | `bootloader_version` |
| `flash_hlcr`, `ram_hlcr`, `flash_cmd_lo_index`, `flash_read_lo_index` | `board_data` with `board_tag = 0x48374250` ("H7BP") |

The board data keeps the mailbox's own layout:

```c
#define H7_BOOT_BOARD_TAG 0x48374250u
typedef struct {
    uint32_t flash_hlcr;
    uint32_t ram_hlcr;
    uint8_t flash_cmd_lo_index;
    uint8_t flash_read_lo_index;
    uint8_t reserved[2];
} h7_boot_board_data_t;

void platform_boot_info_fill(launchcore_boot_info_t *info)
{
    info->ext_mem_flags =
        (g_board_boot_status.hyperram_ok ? LAUNCHCORE_BOOT_INFO_EXT_RAM_OK : 0u) |
        (g_board_boot_status.hyperflash_ok ? LAUNCHCORE_BOOT_INFO_EXT_FLASH_OK : 0u);
    const h7_boot_board_data_t board = {
        .flash_hlcr = g_hb_flash.hlcr, .ram_hlcr = g_hb_ram.hlcr,
        .flash_cmd_lo_index = g_hb_flash.cmd_lo_index,
        .flash_read_lo_index = g_hb_flash.read_lo_index,
    };
    (void)launchcore_boot_info_set_board_data(info, H7_BOOT_BOARD_TAG, &board, sizeof(board));
}
```

`platform_get_reset_reason()` already returns `g_board_boot_status.reset_reason`.
The application replaces each `mb->magic == ... && mb->checksum == ...` test
with one `launchcore_boot_info_read()` at start-up (SystemInit already reads
the mailbox before zeroing `.ext_bss`) and
`launchcore_boot_info_get_board_data(&info, H7_BOOT_BOARD_TAG, ...)` where the
HLCR values and byte-order indices are needed. The application linker script's
64-byte `.boot_mailbox` reservation becomes the generator's
`BOOT_INFO_REGION DTCM` (128 bytes), and the mailbox writes in
`platform_deinit_before_jump()` go away; the cache disable there stays.
