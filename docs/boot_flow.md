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

Before application handoff, LaunchCore disables interrupts, stops SysTick,
disables and clears NVIC interrupts, and calls the board deinitializer. It then
sets VTOR and uses an assembly-only tail to switch to the application's MSP,
restore the reset-time enabled-interrupt state, and branch directly to the
application reset handler without returning through a C stack frame.
