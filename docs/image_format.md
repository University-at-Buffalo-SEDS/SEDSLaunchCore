# Image Format

Each slot starts with `launchcore_image_header_t`, followed by the application
vector table and firmware payload. The header includes image CRC32, SHA-256,
version, XIP/COPY flags, vector table address, entry address, and an Ed25519
signature with the id of the key that made it (see [Signatures](#signatures)).

The payload begins exactly at `slot_base_addr + header_size`, so the header
size is also the vector table's offset in the slot. Packaging defaults to a
`0x200`-byte header (`0x400` with `--cpu cortex-m7` or `--cpu cortex-m33`);
boards with a stricter requirement pass it with `--header-size`.

## Checksums

Every CRC32 field (`image_crc32`, `header_crc32`, metadata, persistent-store
records, bundles, delta headers, provisioning records, boot info and LCRP
frames) is the CRC-32 that Python's `zlib.crc32()` computes: polynomial
0x04C11DB7, reflected input and output, initial value and final XOR
0xFFFFFFFF (check value 0xCBF43926 for `"123456789"`). The host tools use
`zlib.crc32()`; the bootloader and application use `launchcore_crc32()` in
software (`crc32.c`) or on the STM32 CRC unit (`crc32_stm32.c`), with
bit-identical results ([porting guide](porting_guide.md#hardware-crc-32-stm32-crc-unit)).

## Header size and VTOR alignment

VTOR requires the vector table to be aligned to its size rounded up to a power
of two, at least 128 bytes:

| Vector entries (16 + IRQs) | Required alignment | Examples |
| --- | --- | --- |
| up to 32 | `0x80` | |
| 33-64 | `0x100` | |
| 65-128 | `0x200` | STM32G4 (at most 118) |
| 129-256 | `0x400` | STM32H7 (H735: 166), STM32H5 (H523: 149), STM32U5 (U585: 142) |

The vector table sits at `slot_base + header_size`, and slot bases are flash
sector aligned, so in practice the header size must be at least the required
alignment.

| Core | Default header size / vector alignment |
| --- | --- |
| `cortex-m7` | `0x400` |
| `cortex-m33` | `0x400` |
| everything else (e.g. `cortex-m4`) | `0x200` |

The CMake helpers use the same table (`launchcore_get_default_image_header_size()`,
the `CPU` argument of the linker generators), and `tools/mkimage.py --cpu <core>`
picks it as the default `--header-size` and `--vector-alignment`. Explicit
`--header-size`/`--vector-alignment` always win, and invocations without
`--cpu` keep the `0x200` default. Every Cortex-M33 family LaunchCore targets
(STM32H5, STM32U5, STM32U7) has tables of more than 128 entries, so the M33
default is `0x400`; an M33 part with a smaller table (e.g. STM32L5) can keep
`0x200` by passing `--header-size 0x200 --vector-alignment 0x200`, or
`HEADER_SIZE`/`VECTOR_COUNT` to the CMake generators. Both generators accept
`VECTOR_COUNT <entries>`, which sets the required alignment from the part's
table (and, for `launchcore_generate_slot_linker_scripts()`, the default
header size: the larger of `0x200` and that alignment).

### The vector check in `mkimage.py`

`mkimage.py` refuses to package an image whose vector table VTOR cannot use.
It takes the entry count from, in order:

1. `--vector-count N`;
2. `--elf app.elf`: the size of the linked ELF's `.isr_vector` (or `.vectors`)
   section, else of a sized `g_pfnVectors`/`__isr_vector`/`__Vectors` symbol.
   The table must also be linked at `--vector-table` (or at `--load-addr` with
   `--copy-ram`), which catches a slot A link packaged for slot B. An ELF
   without a vector table is an error;
3. otherwise an estimate from the payload: entries after the initial stack
   pointer that are zero (reserved) or Thumb addresses inside the payload (or
   inside the RAM copy for `--copy-ram`), with trailing zeros dropped. Handlers
   outside the payload (for example in ITCM) end the scan early, so the
   estimate can be short but does not overshoot; a payload whose reset vector
   is not in the payload is not checked. Pass `--elf` (preferred) or
   `--vector-count` to be exact.

The check is the same for every slot of a per-slot build and for XIP and
copy-to-RAM images. `--check-vectors` sets what a misaligned table does:

| `--check-vectors` | Effect |
| --- | --- |
| `error` (default) | print the problem and exit non-zero; no image is written |
| `warn` | print a warning and package the image anyway |
| `off` | skip the check |

`warn` and `off` are for unusual cases only, such as a payload whose first
words are not the table the bootloader hands to VTOR. `--vector-alignment` is a
separate hard check of `--vector-table` that `--check-vectors` does not relax.

```sh
python3 tools/mkimage.py --input app_slotB.bin --output app_slotB.img \
  --cpu cortex-m7 --slot-base 0x91040000 --vector-table 0x91040400 \
  --elf app_slotB.elf --version 1.4.0 --xip
```

## Signatures

| Offset | Field | Signed |
| --- | --- | --- |
| 0..95 | magic, header version/size, image size, CRC32, SHA-256, version, `image_flags`, slot base, vector table, load and entry addresses, `min_bootloader_version`, `signature_key_id`, `reserved1` | yes |
| 96..159 | `signature` (Ed25519) | |
| 160..163 | `header_crc32` (covers 0..159) | |

`image_flags`:

| Bit | Flag | Meaning |
| --- | --- | --- |
| 2 | `LAUNCHCORE_IMAGE_FLAG_SIGNED` | `signature` is an Ed25519 signature over `"LCSIG-IMAGE-V1"` (16 bytes, NUL padded) followed by header bytes 0..95, by the key whose id is `signature_key_id` |
| 5 | `LAUNCHCORE_IMAGE_FLAG_NOSIGN` | packaged with `mkimage.py --no-sign` for a no-sign bench bootloader |

`signature_key_id` (formerly `reserved0`) is the first four bytes, little
endian, of SHA-256 of the signing public key; 0 for unsigned images. Because
the payload SHA-256 is inside the signed bytes, the signature covers the whole
image. A signing bootloader runs only signed images; a no-sign bootloader
every image without checking signatures ([security_model.md](security_model.md)).

Packaging and signing:

```sh
python3 tools/mkimage.py ... --output app.slotA.img                       # unsigned, sign later
python3 tools/launchcore_sign.py image --key-file keys/seds-signing.lckey app.slotA.img app.slotB.img
python3 tools/mkimage.py ... --sign-key keys/seds-signing.lckey --output app.img  # package and sign
python3 tools/mkimage.py ... --no-sign --output app.bench.img             # bench boards only
python3 tools/inspect_image.py app.slotA.img                              # shows the signing state
```

Signing never changes the payload or the layout: it sets the two fields and
the flags and recomputes `header_crc32`, so a CI job can package and a
release machine can sign.
