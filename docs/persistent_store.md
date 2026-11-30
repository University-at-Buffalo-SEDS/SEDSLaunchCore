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
