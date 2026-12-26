# Persistent Store

LaunchCore provides a bootloader-managed flash journal for settings that must
survive application and bootloader updates. Board layouts reserve
`persistent_data_base`, `persistent_data_size`, and
`persistent_data_erase_size`. Set `persistent_data_write_size` to the flash
programming unit required for record write addresses and lengths. The value must
be a power of two from 4 through 32 bytes, and `persistent_data_base` must be
aligned to it. Zero retains the legacy 4-byte default. The persistent range
must not overlap any application, staging, metadata, or bootloader erase range.

```c
launchcore_persist_init();
launchcore_persist_set(key, value, value_size);
launchcore_persist_get(key, value, &value_size);
launchcore_persist_delete(key);
```

Keys are 32-bit integers and values are at most
`LAUNCHCORE_PERSIST_MAX_VALUE_SIZE` bytes. Records carry CRC32 and sequence
numbers. The partition is split into two erase-aligned banks. Compaction copies
current records to the inactive bank and commits that bank only after every
copy completes, leaving the previous bank authoritative after an interruption.
Records are padded to `persistent_data_write_size` and written as one aligned
programming operation.

Each bank starts with a 16-byte header (magic, version, size, generation,
header CRC) and a 4-byte commit word, programmed last. With write units of up
to 16 bytes the commit word sits at bank offset 16 and records start at the
first write unit at or after offset 20 (20, 24 or 32 bytes for 4, 8 or 16-byte
units). A write unit larger than 16 bytes, such as the STM32H7 32-byte flash
word that may be programmed only once, would hold the header and the commit
word together, so the header takes unit 0, the commit word unit 1 (each
written as one whole unit padded with erased bytes) and records start at
unit 2 (offset 64 for 32-byte units). Every gap between these parts stays
erased. Every persist write starts on a unit boundary and touches only units
not programmed since the bank was erased; with units larger than 16 bytes each
write is also a whole number of units.

Applications should reserve a key for their schema version and migrate records
after a successful firmware update. This API is for settings and small state
records, not bulk logs or filesystem workloads.

## Free space and compaction on demand

A strict write that finds no room for its record in the active bank compacts
first: it erases the other bank, copies the latest record of every key into
it, appends, and commits. The erase stalls code fetches from that flash bank
for its duration (milliseconds to tens of milliseconds), at whatever moment
the write happens.

- `launchcore_persist_space_strict(&space, &info)` is read-only. It reports
  the bank size, the next append offset (`used`), the bytes appends get before
  a write must compact (`free`), and the records end and free bytes right
  after a compaction (`live`, `free_after`). HEALTHY journal only (VIRGIN
  returns `NOT_FOUND`).
- `launchcore_persist_reserve_strict(min_free, &compacted, &info)` writes
  nothing when at least `min_free` bytes are free. Otherwise it compacts now,
  without adding a record: the older bank's history is checked, the other bank
  is erased and gets the latest record of every key (tombstones included), the
  source is checked again, and the commit word is programmed last. A power cut
  leaves the old bank authoritative; `launchcore_persist_repair_interrupted_strict()`
  erases the uncommitted bank at the next boot. It returns `NO_SPACE`, having
  written nothing, when even a compacted bank has less than `min_free` free.
  The caller holds the same exclusive store ownership as for the strict
  writers.
- `LAUNCHCORE_PERSIST_RECORD_SPAN(value_size, write_size)` is the bytes one
  record takes (a 24-byte header plus the value, rounded up to the layout's
  `persistent_data_write_size`), so a budget is the sum of the spans of the
  writes to come.

A board that must not compact during some phase (in flight) calls the reserve
beforehand at a quiet time (on the pad) with the room that phase's writes
need. `tests/unit/test_persist_reserve.c` checks the space against real
appends, that the reserve compacts once and the budgeted writes then erase
nothing (and do erase without it), that tombstones and every committed record
survive, `NO_SPACE` without writing, and a power cut at every program and
erase step of the reserve (and inside the repair that follows).

## Cost of a strict write

Before appending, a strict write (and the reserve) checks the older bank's
history: every key the older bank holds must still be in the newer bank
unless it was deleted there, never at an older sequence, and identical at an
equal sequence (the same check `launchcore_persist_get_strict` makes for one
key). It scans each bank once into a table of up to
`LAUNCHCORE_PERSIST_HISTORY_KEYS` keys (24 by default, on the stack) and checks
the keys in order of first appearance, so the first failure and the reported
info are those of the per-key check. An older bank with more keys
falls back to running `get_strict` per older record, which reads the whole
store once per record (about 1.18 million reads, 13.7 MB, for one write on a
nearly full 8 KiB bank). Measured with `tests/unit/test_persist_history.c`, one
write on a nearly full bank whose predecessor is as full:

| Banks | Write unit | Records per bank | Reads | Bytes read |
| --- | --- | --- | --- | --- |
| 8 KiB | 16 B | 254 | 10,187 | 115,536 |
| 2 KiB | 8 B | 61 | 2,516 | 28,792 |

The same test compares the table form with the per-record form on generated
histories (valid, and with each violation), more keys than the table, and
every image a power cut leaves in a strict write, delete, reserve and boot
repair: the same status, info and flash image every time. The table's frame
(1,040 B at -Os on Cortex-M4/M7/M33) is smaller than the per-record chain it
replaces, so the deepest stack of a write is unchanged: 1,576 B from
`launchcore_persist_set_strict`, as before. A static table was tried first;
its 1,152 B overflowed the RAM of a board application.

## Strict journal repair after power loss

The strict reader (`launchcore_persist_probe_strict`/`get_strict`) reports any
non-blank uncommitted bank or torn record as CORRUPT, so a power loss inside a
write leaves strict users unable to read the store until it is repaired.
`launchcore_persist_repair_interrupted_strict()` is the opt-in repair for the
exclusive storage owner at boot, before any other storage user. It changes only
states a power loss inside a LaunchCore write can produce, and it never drops a
record a write reported as stored:

- a bank that holds no journal commit (an interrupted provisioning, compaction
  or commit, or bytes an older flash layout left there, such as a stale
  metadata copy) is erased; with no committed bank left the store is VIRGIN;
- a bank with a commit word under a damaged header is erased only beside a
  clean committed bank (it was the non-active bank being erased);
- an older committed bank beside a clean newer one is erased;
- a torn final record of the newest bank is dropped by compacting the intact
  records into the other bank, committing it, and erasing the torn bank.

A corrupt record followed by data, equal or gapped generations, exhausted
generations or sequences, and IO errors are left unchanged. A power loss inside
the repair leaves a state the next call repairs.
