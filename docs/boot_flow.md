# Boot Flow

Reset enters internal flash. LaunchCore initializes minimal hardware and reads
the newest valid metadata copy. A userspace update marks a completed transfer as
pending; the bootloader treats that state as a request to verify, not proof that
the image is valid. It rereads a pending image in bounded chunks and validates
its CRC32 and SHA-256, and its Ed25519 signature on signing builds, before
jumping through the application vector table. A failed pending image is marked
bad and the confirmed slot is used as fallback. With `LAUNCHCORE_VERIFY_AT_BOOT`
(the default on signing builds) a confirmed image gets the same full check on
every boot; if it fails, it is marked bad and the other slot boots, or
recovery runs when neither verifies ([security_model.md](security_model.md)).

## Metadata records

Metadata is a two-page journal. Each commit writes a whole record (with a
higher sequence and a CRC-32) to the page that does not hold the newest
record, erasing that page first, and reads it back. The bootloader and the
application both read the valid record with the highest sequence. A power cut
during a commit leaves a page that fails its CRC (or is blank), and the other
page's record, the previous state, stands. A failed commit therefore never
loses state, but it does leave the page it was writing erased or torn: an
erased page next to an intact one is the visible trace of a commit that
stopped after its erase (DAQ, 2026-11-30: a timed-out cache invalidation made
the storage driver report an erase failure).

A storage driver error while reading either page is different from an invalid
page: `launchcore_metadata_read_latest()` returns `ERR_STORAGE` with the
default record in its output (never the caller's uninitialised memory), and
the bootloader goes to recovery without committing anything, as it does when
`launchcore_storage_init()` fails. The records may still be intact, so they
are neither replaced nor used to pick a slot.

## Adopting a newly flashed image

A factory or SWD flash writes Slot A without going through the update API.
When the metadata already holds a record (an older firmware's, possibly with a
higher sequence than the factory image's sequence-1 record), that record names
an image that is no longer in the slot. Before choosing a slot the bootloader
therefore compares the image hash in Slot A's header with the hash the newest
record names. When they differ and the image passes every boot check (header,
slot base, CRC-32, SHA-256 and, on a signing bootloader, the Ed25519 signature
by a built-in key; on a no-sign bootloader the integrity checks), it commits a
new record that makes Slot A the **pending** image with `boot_attempts` 0
(`launchcore_adopt_flashed_image()`, `update_result` PENDING). From there the
ordinary trial applies: every start counts an attempt, the application's
`launchcore_confirm_boot()` confirms it, and after `max_boot_attempts`
unconfirmed starts the slot is marked bad with
`LAUNCHCORE_METADATA_FLAG_SLOT_A_TRIAL_FAILED`: the record keeps that image's
hash, so the same image is never adopted again (no boot loop), while flashing
a different image starts a new trial. When the slot was marked bad for any
other reason (an unsigned, foreign-key or corrupt image was flashed over a
good one), re-flashing the image the record still names is adopted too, so a
board without a recovery link comes back with an SWD flash. If Slot A was the
confirmed slot, it stops being the confirmed fallback (the old image is gone).

Adoption is skipped, and the earlier behaviour applies, when:

- no valid record exists (blank metadata still means "wait in recovery", as
  the external-flash factory flow uses it);
- the application asked for recovery, or an update owns the slot (bootloader
  update, staged install, delta apply/rollback flags, Slot A `WRITING` or the
  update target);
- another slot is pending;
- the image fails any check: a signing bootloader refuses unsigned images and
  images signed by an unknown key; corrupt or wrong-slot images fail on every
  build. The boot loop then rejects the slot (marked bad with
  `LAUNCHCORE_VERIFY_AT_BOOT`) and the bootloader holds in recovery;
- the weak policy hook `launchcore_adopt_image_allowed()` refuses it (the
  place for an anti-rollback floor; the default allows older versions).

Without a payload check (no-sign builds), a confirmed slot whose header hash
differs from the record (an image that adoption refused) is no longer booted.

The adoption record is one journaled commit; a power cut while it is written
leaves the previous record, and the next boot adopts again.

## Recovery

Every path that cannot boot an image calls `launchcore_recovery_run()` (the
board's recovery transport, LCRP on boards that have one) and then
`launchcore_recovery_hold()`, which never returns on target: it feeds the
watchdog and calls `platform_recovery_idle()` (a board's LED blink code)
forever. `main()` no longer returns into the startup code's idle loop. The
watchdog is fed so a persistent fault does not become a reset loop that
commits metadata on every boot. A held board is reflashed over SWD or through
the STM32 ROM bootloader (BOOT0).

Before application handoff, LaunchCore disables interrupts, stops SysTick,
disables and clears NVIC interrupts, and calls the board deinitializer. It then
sets VTOR and uses an assembly-only tail to switch to the application's MSP,
restore the reset-time enabled-interrupt state, and branch directly to the
application reset handler without returning through a C stack frame.
