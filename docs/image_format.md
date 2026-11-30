# Image Format

Each slot starts with `launchcore_image_header_t`, followed by the application
vector table and firmware payload. The header includes image CRC32, SHA-256,
version, XIP/COPY flags, vector table address, entry address, and reserved
signature space.

The payload begins exactly at `slot_base_addr + header_size`. Packaging defaults
to a `0x200`-byte header so Cortex-M vector tables have a safe VTOR alignment;
boards with a stricter requirement must pass it with `--vector-alignment`.

## Header size and VTOR alignment

VTOR requires the vector table to be aligned to its size rounded up to a power
of two (at least 128 bytes). A table of up to 128 entries fits the `0x200`
default; STM32H7 parts (Cortex-M7, 16 + 150 vectors = 664 bytes) need `0x400`,
so the header there is `0x400` bytes and the vector table sits at
`slot_base + 0x400` in every slot. STM32G4 tables (at most 118 entries) fit
`0x200`, but STM32H5 (H523: 149 entries) and STM32U5 (U585: 142 entries)
tables are larger than 128 entries and need a `0x400` header even though their
Cortex-M33 core defaults to `0x200`.

| Core | Default header size / vector alignment |
| --- | --- |
| `cortex-m7` | `0x400` |
| everything else | `0x200` |

The CMake helpers use the same table (`launchcore_get_default_image_header_size()`,
the `CPU` argument of the linker generators), and `tools/mkimage.py --cpu <core>`
picks it as the default `--header-size` and `--vector-alignment`. Explicit
`--header-size`/`--vector-alignment` always win, and invocations without
`--cpu` behave exactly as before. A board whose table is larger than its
core's default (for example an STM32H5 or STM32U5, whose M33 tables have more
than 128 entries) passes the larger header explicitly (`0x400`).

`mkimage.py` also checks the table itself:

- `--vector-count N` fails unless `--vector-table` meets the alignment `N`
  entries need.
- Without it, the table length is estimated from the payload (entries that are
  zero or Thumb addresses inside the payload) and a misaligned table produces a
  warning; `--check-vectors error` makes that fatal and `--check-vectors off`
  disables it. The estimate only stops short when handlers live outside the
  payload (for example in ITCM), so it does not report false misalignments for
  conventional tables.

```sh
python3 tools/mkimage.py --input app_slotB.bin --output app_slotB.img \
  --cpu cortex-m7 --slot-base 0x91040000 --vector-table 0x91040400 \
  --vector-count 166 --version 1.4.0 --xip
```
