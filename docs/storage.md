# Routing Storage Driver

`bootloader/src/storage_route.c` (header `launchcore/storage_route.h`) is an
optional `launchcore_storage_driver_t` that composes several backend storage
drivers by address range. On top of routing it can enforce flash geometry per
route and erase slots lazily, sector by sector, on first write. It is opt-in:
boards that do not add `storage_route.c` to their source list are unchanged,
and the core never calls it directly.

Use it when a board's storage spans more than one device, for example internal
flash for metadata, the persistent store and bootloader staging plus external
NOR or HyperFlash for the A/B slots, or when a large slot makes an up-front
erase too slow.

## Setup

```c
#include "launchcore/storage_route.h"

static const launchcore_storage_route_table_t board_routes = {
    .layout = &board_layout,
    .routes = board_route_list,
    .route_count = 2u,
};

launchcore_storage_route_configure(&board_routes);
launchcore_storage_set_driver(&launchcore_storage_route_driver);
launchcore_storage_init();
```

There is one routing driver per program. `launchcore_storage_route_configure()`
validates the table, clears all lazy-erase and unit-map state, and returns
`LAUNCHCORE_STORAGE_ERR_INIT` for an invalid table. The driver then stays
unconfigured and every call fails with `LAUNCHCORE_STORAGE_ERR_INIT`, so
`launchcore_update_begin()` fails cleanly with `LAUNCHCORE_ERR_FLASH`.
The table, its windows and unit maps must stay valid while in use (normally
`static const`, with unit maps in RAM).

The table is rejected when routes overlap, a route is empty or runs past
4 GiB, a backend lacks `init`/`erase`/`write`/`read`, the route size is not a
multiple of its erase size or program unit, the erase size is not a multiple
of the program unit, a writable window lies outside its route, a lazy route
has no erase size, or the lazy routes together hold more than
`LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS` sectors.

## Routing rules

- Each route owns `[base, base + size)` and forwards requests to its backend
  with the address unchanged.
- A request must lie entirely inside one route. A request in no route (a hole),
  or one that straddles two routes, fails with `LAUNCHCORE_STORAGE_ERR_RANGE`.
  The driver never splits a request.
- Zero-length requests go to the backend owning the address, which decides.
- `init()` initialises each distinct backend once, in table order, and returns
  the first failure. It does not reset lazy-erase state: the core calls
  `init()` again at every update begin.
- `enable_memory_mapped()` is forwarded to each distinct backend of the routes
  flagged `LAUNCHCORE_STORAGE_ROUTE_MEMORY_MAPPED` and returns the first
  failure; with no flagged route it returns OK.
- `is_executable_addr()` asks the backend owning the address; addresses
  outside every route are not executable.
- `layout()` returns the table's layout.
- Several routes may share a backend, for example a lazy route for the slots
  and an eager route for metadata on the same external chip.

## Per-route attributes

| Field / flag | Effect |
| --- | --- |
| `geometry.erase_size` | Erases must be sector aligned relative to the route base and a whole number of sectors (`ERR_RANGE`). Zero: unchecked. |
| `geometry.program_unit` | Writes must start on a unit boundary relative to the route base (`ERR_RANGE`). 0 or 1: byte programmable. |
| `LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT` | A write may end inside a unit. The backend pads the rest with 0xFF and the whole unit counts as programmed. Without the flag, lengths must be whole units. |
| `LAUNCHCORE_STORAGE_ROUTE_NO_REPROGRAM` | A unit may be programmed only once per erase (see below). |
| `LAUNCHCORE_STORAGE_ROUTE_LAZY_ERASE` | Erase on first write (see below). Requires `erase_size`. |
| `LAUNCHCORE_STORAGE_ROUTE_MEMORY_MAPPED` | Forward `enable_memory_mapped()` to this backend. |
| `writable`, `writable_count` | Optional write protection. Every erase and write must lie inside one window, otherwise `ERR_RANGE`. Reads are not restricted. |
| `unit_map` | Optional RAM bitmap, one bit per program unit of the route (`LAUNCHCORE_STORAGE_ROUTE_UNIT_MAP_WORDS(size, unit)` words). Makes no-reprogram exact within a session. |

The routing layer only checks rules. Programming, page splitting, ECC padding,
cache maintenance and read-back verification stay in the backend. The router
does not prevent reads from a bank that is being erased: on single-bank parts
(STM32H7 internal flash) code and data must not execute or read from the bank
during an erase, which is the backend's job.

### No re-program

Flash with ECC or flash words (STM32H7 internal flash: 32-byte words;
HyperFlash: 16-byte ECC units) must never program the same unit twice without
an erase. With `NO_REPROGRAM`, a write is refused with
`LAUNCHCORE_STORAGE_ERR_WRITE`, before anything is programmed, unless every
unit it touches, including the padded tail unit:

1. reads back as erased (all 0xFF) through the backend, and
2. when `unit_map` is set, has not been programmed in this session.

An erase clears the map bits of the units it erases. The map is RAM only and is
cleared by `launchcore_storage_route_configure()`. Across a reset the read-back
check is all that remains, so a unit programmed with all-0xFF data in an
earlier session cannot be told from an erased one. The check costs one backend
read of the written range per write.

### Lazy erase

A full-slot erase of a 16 MiB HyperFlash slot takes about 50 s, most of it on
sectors the new image never uses. On a `LAZY_ERASE` route an erase request
only arms its sectors, and each sector is erased right before its first write.
Every LaunchCore path that erases a region before writing it works unchanged
and becomes lazy: `launchcore_update_begin()`, `launchcore_recovery_install_begin()`,
bundle and delta updates, the bootloader's staged copy, and the recovery
`ERASE_SLOT` command.

Two RAM bits per sector record whether an erase is owed (*pending*) and
whether the sector was erased in this session (*erased*). Rules:

- An erase request must be sector aligned. It marks its sectors pending, then
  erases the first sector immediately, so a stale image header never survives
  the request and the header write that follows is quick.
- A write first checks that every sector it touches is pending or erased in
  this session. If any is neither, the write is refused with
  `LAUNCHCORE_STORAGE_ERR_WRITE`: a sector never counts as erased unless it was
  erased in this session.
- In sectors already erased, the touched units must be unprogrammed (the
  no-re-program check above always applies on lazy routes). A write that would
  need a second erase is refused before anything is erased or programmed.
- Then each pending sector the write touches is erased once, and the backend
  write is issued. Writes may straddle sector boundaries, start mid-sector, and
  arrive in any order. Non-overlapping writes within a sector are fine.
- A new erase request re-arms its sectors, so the next write erases them again.

#### Power loss

The bitmaps live only in RAM. After a reset or power loss no sector counts as
erased, and writes into the lazy route fail until an erase request re-arms
them. An interrupted update therefore leaves stale data that is erased again on
the next attempt, before each sector is rewritten. Metadata keeps the slot
`WRITING` from update begin until `launchcore_update_finish()` validates the
image (CRC32 and SHA-256 over `image_size`), so a partly written slot is never
bootable. Sectors past the image keep whatever they held, which validation
never reads.

Lazy routes together may hold at most `LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS`
sectors (default 256, which is 64 MiB of 256 KiB sectors). The cost is two bits
of RAM per sector, only in builds that compile `storage_route.c`. Override the
macro through `LAUNCHCORE_CONFIG_FILE` (see [porting_guide.md](porting_guide.md)).
Put only regions that are erased before they are written (slots, staging) on a
lazy route. Metadata and the persistent store need eager erases: their readers
check blank space after an erase.

## Example: STM32H7 prototype map

`tests/unit/test_storage_route_h7.c` builds this table over mock backends and
runs metadata commits and a full HyperFlash slot update through it.

```c
static const launchcore_storage_window_t internal_writable[] = {
    {0x08020000u, 0x00020000u}, /* metadata 0 */
    {0x08040000u, 0x00020000u}, /* metadata 1 */
    {0x08060000u, 0x00040000u}, /* persistent store */
    {0x080A0000u, 0x00020000u}, /* bootloader staging */
};
static const launchcore_storage_window_t hyperflash_writable[] = {
    {0x90040000u, 0x01000000u}, /* slot A */
    {0x91040000u, 0x01000000u}, /* slot B */
};
static uint32_t internal_words[LAUNCHCORE_STORAGE_ROUTE_UNIT_MAP_WORDS(0x00100000u, 32u)];

static const launchcore_storage_route_t routes[] = {
    {   /* internal flash: 1 MiB, 128 KiB sectors, 32-byte flash words */
        .base = 0x08000000u, .size = 0x00100000u, .driver = &h7_internal_flash_driver,
        .geometry = {0x00020000u, 32u},
        .flags = LAUNCHCORE_STORAGE_ROUTE_NO_REPROGRAM | LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT,
        .writable = internal_writable, .writable_count = 4u, .unit_map = internal_words,
    },
    {   /* HyperFlash: 64 MiB, 256 KiB sectors, 16-byte ECC units, XIP */
        .base = 0x90000000u, .size = 0x04000000u, .driver = &h7_hyperflash_driver,
        .geometry = {0x00040000u, 16u},
        .flags = LAUNCHCORE_STORAGE_ROUTE_LAZY_ERASE | LAUNCHCORE_STORAGE_ROUTE_NO_REPROGRAM |
                 LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT | LAUNCHCORE_STORAGE_ROUTE_MEMORY_MAPPED,
        .writable = hyperflash_writable, .writable_count = 2u,
    },
};
```

The HyperFlash backend splits programs at 512-byte page boundaries and pads the
final ECC unit with 0xFF. The internal backend programs whole 32-byte flash
words padded with 0xFF.
