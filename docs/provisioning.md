# Device Provisioning

Secrets that differ per vehicle or per board (the SEDSnet end-to-end key, a
device name, a calibration or configuration blob) do not belong in a shared
firmware image: images live in external flash on some boards, are copied
around, and anyone with one image would hold every board's secrets. Instead
the flash tool hands them to the **bootloader**, which checks and stores them
in a **provisioning record** in internal flash. The application reads them
with `launchcore_provision_get()`.

```
flash tool --LCRP PROV_*--> bootloader --checks--> internal flash (provision_base)
                                                         |
application <--launchcore_provision_get()----------------+
```

## The record

`launchcore/provision.h`. A blob (at most `LAUNCHCORE_PROVISION_MAX_SIZE`,
1024 bytes by default) of little-endian fields:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | magic `0x5650434C` ("LCPV") |
| 4 | 2 | format version `1` |
| 6 | 2 | header size `64` |
| 8 | 4 | total size (header + entries + signature) |
| 12 | 4 | sequence (>= 1) |
| 16 | 4 | signing key id (0 when unsigned) |
| 20 | 2 | entry count |
| 22 | 2 | flags (bit 0: signed) |
| 24 | 16 | device UID binding (all zero: any device) |
| 40 | 24 | reserved, zero |
| 64 | ... | entries: `u16 tag, u16 length, data, zero padding to 4 bytes` |
| end-64 | 64 | Ed25519 signature over `"LCSIG-PROV-V1"` and every preceding byte (zero when unsigned) |

Well-known tags: `0x0001` device name (UTF-8), `0x0002` E2E key (32 bytes),
`0x0003` E2E key id (u32), `0x0004` board config (opaque), `0x0005` vehicle id
(UTF-8). `0x8000`-`0xFFFE` are free for boards. A tag appears at most once.

Stored, the blob follows a 16-byte record header (`magic "LCPR"`, blob size,
blob CRC-32, header CRC-32) and is padded to `LAUNCHCORE_PROVISION_WRITE_ALIGN`
(32) bytes, which suits every flash program unit LaunchCore supports.

## What the bootloader checks

`launchcore_provision_install()` (bootloader only, `provision_install.c`), in
order:

1. **Structure**: sizes, entries ending exactly at the signature, valid and
   unique tags, zero padding and reserved bytes.
2. **Signature**: signing bootloaders need flag 1, a key id of a built-in key
   and a valid Ed25519 signature; no-sign bootloaders accept signed blobs
   without checking them, and unsigned ones whose signature bytes are zero.
   A random host on the recovery link therefore cannot overwrite secrets.
3. **Device binding**: a non-zero UID must equal
   `launchcore_platform_device_uid()` (the STM32 96-bit UID in the
   `stm32h7_external_basic` template). Boards without the hook refuse bound
   blobs.
4. **Sequence**: strictly greater than the stored record's, so an old signed
   blob holding a retired key cannot be replayed. Sending exactly the stored
   blob again succeeds without writing. A missing or corrupt record accepts
   any sequence.

Then it erases the provisioning region, writes the record and reads it back.
A power loss in between leaves the board unprovisioned (the application sees
`LAUNCHCORE_PROVISION_ERR_NONE` or `ERR_CORRUPT`); provision again.

LCRP never exports the record: PROV_STATUS and PROV_COMMIT report only the
state, sequence, size, key id and SHA-256 of the blob, which lets the flash
tool verify the write without reading secrets back.

## Where it lives

Add the region to the board layout:

```c
static const launchcore_storage_layout_t layout = {
    /* ... */
    .provision_base = 0x080C0000u,   /* whole erase units of internal flash */
    .provision_size = 0x00020000u,
};
```

Rules:

- **Internal flash**, so readout protection covers it and an RDP 1 -> 0
  regression erases it with everything else.
- Whole erase units, overlapping no other region (the bootloader refuses to
  provision otherwise: `ERR_UNSUPPORTED`).
- Writable by the bootloader's storage driver (add it to the bootloader's
  writable windows), and **not** by the application's: the application only
  reads it.
- Not part of the persistent store: `persist.c` never touches it, and a
  persistent-store format change never loses secrets.

`stm32h7_external_basic` uses sector 6 (`0x080C0000`, 128 KiB). A G4 board
can use one 2 KiB page; size it to one erase unit of at least
`16 + LAUNCHCORE_PROVISION_MAX_SIZE` rounded up to 32 bytes.

## Application API

Compile `bootloader/src/provision.c` into the application (it is in
`launchcore_core`). The storage driver must be registered and able to read
the region.

```c
#include "launchcore/provision.h"

uint8_t key[32];
size_t len;
launchcore_provision_status_t st =
    launchcore_provision_get(LAUNCHCORE_PROVISION_TAG_E2E_KEY, key, sizeof(key), &len);
if (st == LAUNCHCORE_PROVISION_OK && len == sizeof(key)) {
    sedsnet_set_e2e_key(key);          /* the board's own use */
}
memset(key, 0, sizeof(key));           /* do not leave secrets on the stack */

launchcore_provision_info_t info;
if (launchcore_provision_info(&info) == LAUNCHCORE_PROVISION_OK) {
    /* info.sequence, info.blob_size, info.key_id, info.sha256, info.device_uid */
}
```

| Status | Meaning |
| --- | --- |
| `OK` | entry copied, `*out_len` set |
| `ERR_NONE` | nothing provisioned (blank region) |
| `ERR_CORRUPT` | record fails its CRC or structure |
| `ERR_NOT_FOUND` | no entry with that tag |
| `ERR_TOO_SMALL` | buffer too small; `*out_len` holds the size needed |
| `ERR_UNSUPPORTED` | the layout has no provisioning region |
| `ERR_STORAGE` | storage read failed |

Every call validates the record's CRC. The application should treat a
missing E2E key as "not provisioned" (stay off the radio link, report it),
never fall back to a key compiled into the image.

## Making and sending blobs

The flash tool does it during factory flashing (it reads the board's UID and
current sequence from CAPS/PROV_STATUS):

```sh
python3 tools/launchcore_flash.py --profile board.flash.json --key-file keys/seds-signing.lckey \
    --provision-entry device-name=str:h7-001 --provision-entry e2e-key=secret:e2e \
    --provision-entry e2e-key-id=u32:0x48370001
```

`TAG=KIND:VALUE` with KIND `str`, `hex`, `u32`, `file` (raw bytes) or
`secret` (a named secret from the key file, never written anywhere). Offline:
`launchcore_sign.py provision --key-file ... --sequence N --entry ... --output blob`
then `launchcore_recover.py PORT --provision blob`. A blob file holds secrets
in plaintext: delete it after use.
