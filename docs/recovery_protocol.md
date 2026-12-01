# Recovery Protocol

LaunchCore has two recovery interfaces:

- **LCRP**, a binary framed protocol that installs a full slot-A image over a
  byte link (UART, USB CDC, ST-Link VCP) and, from revision 2, reports the
  bootloader's capabilities and stores a provisioning record
  ([provisioning.md](provisioning.md)). LaunchCore owns the protocol core
  (`bootloader/src/recovery_lcrp.c`, `launchcore/recovery_lcrp.h`) and the host
  tool (`tools/launchcore_recover.py`); a board supplies only byte I/O hooks.
- A small text command parser, `launchcore_recovery_handle_command()` in
  `bootloader/src/recovery.c` (`HELLO`, `GET_INFO`, `GET_METADATA`,
  `ERASE_SLOT`, `VERIFY_SLOT`, `SET_PENDING`, `RESET`), for boards that bring
  their own transport.

Both are opt-in. Without them `launchcore_recovery_run()` is an empty, weak
stub that a board may override. Whatever it does, when it returns the
bootloader stays in `launchcore_recovery_hold()` (feeds the watchdog, calls
the board's `platform_recovery_idle()` for a status indication, never returns
on target); see [boot_flow.md](boot_flow.md#recovery). A board without a
recovery transport is reflashed over SWD or the STM32 ROM bootloader (BOOT0).
LaunchCore does not jump into the ROM bootloader on its own: it reconfigures
communication pins (USART, FDCAN, SPI, I2C, USB) that a board may also wire
to outputs.

## LCRP wire format

All integers are little endian. Every frame, in both directions, is a 16-byte
header followed by `length` payload bytes:

| Offset | Size | Field | Notes |
| --- | --- | --- | --- |
| 0 | 4 | `magic` | `0x5052434C`, the ASCII bytes `LCRP` |
| 4 | 1 | `version` | `1` |
| 5 | 1 | `opcode` | request opcode; responses use `opcode | 0x80` |
| 6 | 2 | `length` | payload bytes, at most 256 (responses: 8, or 8 + opcode data) |
| 8 | 4 | `offset` | request argument; in responses the status |
| 12 | 4 | `crc32` | CRC-32 (zlib/IEEE) of header bytes 0..11, continued over the payload |

Requests:

| Opcode | Name | `offset` | Payload | Effect |
| --- | --- | --- | --- | --- |
| 1 | INFO | 0 | none | report state; claims the listen window |
| 2 | BEGIN | image size | none | `launchcore_recovery_install_begin()`: erase slot A |
| 3 | DATA | byte offset | 1..256 image bytes | `launchcore_recovery_install_write()` |
| 4 | FINISH | 0 | none | validate (header, CRC32, SHA-256, slot base), mark slot A pending, clear the metadata recovery request, reset |
| 5 | ABORT | 0 | none | abandon the active install (slot A is marked bad) |
| 6 | RESET | 0 | none | reset the board |
| 7 | CAPS | 0 | none | report capabilities (revision 2) |
| 8 | PROV_BEGIN | blob size | none | start receiving a provisioning blob (`LAUNCHCORE_PROVISION_MIN_SIZE`..`LAUNCHCORE_PROVISION_MAX_SIZE`) |
| 9 | PROV_DATA | byte offset | 1..256 blob bytes | in order |
| 10 | PROV_COMMIT | 0 | none | `launchcore_provision_install()`: check and store; the RAM copy is wiped either way |
| 11 | PROV_STATUS | 0 | none | report the stored record (never its contents) |

FINISH's `offset` is 0, or `LAUNCHCORE_LCRP_FINISH_STAY` (1) on revision 2:
after a successful install the bootloader stays in recovery instead of
resetting, so the host can provision and then send RESET. Other FINISH
offsets answer 2. FINISH also applies the signature policy
([security_model.md](security_model.md)) and answers 7 for an unsigned image
on a signing bootloader, an untrusted key or a bad signature (no-sign
bootloaders check no signatures).

Each valid request gets exactly one response: `opcode | 0x80`, `offset` set to
a `launchcore_recovery_status_t` (0 ok, 1 unknown command, 2 bad argument,
3 storage, 4 bad state/offset, 5 bad image, 6 no space, 7 signature refused,
8 provisioning rollback, 9 provisioning bound to another device) and a payload
starting with `{u32 expected_offset, u32 slot_a_size}`. `expected_offset` is
the next DATA offset the bootloader will accept (for PROV_* requests: the
next PROV_DATA offset); `slot_a_size` comes from the storage layout. CAPS,
PROV_COMMIT and PROV_STATUS append opcode data after these 8 bytes; every
other response is exactly 8 bytes, as in revision 1.

### Revision 2 data

CAPS (52 bytes after the standard 8):

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 2 | LCRP revision (`2`) |
| 2 | 2 | features: bit 0 provisioning, bit 1 FINISH_STAY, bit 2 device UID available |
| 4 | 4 | `LAUNCHCORE_BOOTLOADER_VERSION` |
| 8 | 4 | slot A base |
| 12 | 4 | `LAUNCHCORE_LCRP_WRITE_ALIGN` |
| 16 | 1 | signing mode: 0 no-sign, 1 Ed25519 |
| 17 | 1 | number of built-in keys |
| 18 | 2 | `LAUNCHCORE_PROVISION_MAX_SIZE` |
| 20 | 16 | up to four key ids (zero padded) |
| 36 | 16 | device UID (zero when unavailable) |

PROV_COMMIT and PROV_STATUS (48 bytes after the standard 8): `u32 state`
(0 not provisioned, 1 valid, 2 corrupt, 3 no provisioning region), `u32
sequence`, `u32 blob size`, `u32 key id`, `u8 sha256[32]` of the stored blob.

Revision 1 bootloaders answer opcodes 7-11 with status 1 (unknown command),
and ignore FINISH's offset (they always reset); the host tool checks CAPS
before using FINISH_STAY or provisioning. The frame format (`version` 1) is
unchanged, so revision 1 hosts work with revision 2 bootloaders.

Rules enforced by the core:

- DATA must arrive in order (`offset == expected_offset`), lie within the size
  given to BEGIN, and have its offset and every non-final length be a multiple
  of `LAUNCHCORE_LCRP_WRITE_ALIGN`. Violations answer 4 (bad state).
- A first DATA chunk that covers the image header's `slot_base_addr` field
  (bytes 68..71) must name slot A's base, otherwise it answers 2 (bad argument)
  before anything is written. FINISH checks the slot base again.
- INFO, BEGIN, FINISH, ABORT and RESET with a payload answer 2.
- Frames with a bad CRC, an unknown version or a length above 256 are dropped
  without an answer; the receiver hunts for the next magic. After a magic, the
  rest of the frame must arrive within `LAUNCHCORE_LCRP_FRAME_TIMEOUT_MS`.
- BEGIN while an install is active aborts it and starts again
  (`LAUNCHCORE_LCRP_BEGIN_RESTARTS`).
- After answering FINISH (ok) or RESET, the core flushes the link, waits
  `LAUNCHCORE_LCRP_RESET_DELAY_MS` and calls the board's reset hook.

`tests/fixtures/lcrp_golden.txt` holds reference request/response bytes taken
from the original ActuatorBoard26 implementation; the C and Python tests both
replay it. (Its unknown-opcode exchange uses opcode 0x7F since revision 2.)

## Listen-after-reset window

A bootloader that is about to boot a valid image can give a host a short
window to claim recovery: `launchcore_lcrp_listen()` waits for a valid INFO
frame and returns true if one arrived within the window. That INFO is answered
as soon as the serve loop starts, so the host sees no difference from a board
that was already in recovery. A valid frame with any other opcode ends the
window with false. `LAUNCHCORE_LCRP_LISTEN_WINDOW_MS` (300 ms) sets the
default window; `launchcore_lcrp_listen_after_reset()` listens once per boot
and is meant to back `platform_recovery_requested()`.

`launchcore_recover.py --wait-for-bootloader SECONDS` sends INFO every 20 ms
so it lands inside the window after a reset (manual, or `--reset-command`).

## Board integration

Compile `bootloader/src/recovery_lcrp.c` into the bootloader and implement a
port:

```c
#include "launchcore/platform.h"
#include "launchcore/recovery_lcrp.h"

static bool uart_read_byte(uint8_t *byte, uint32_t timeout_ms);  /* may poll once */
static void uart_write(const uint8_t *data, size_t len);
static void uart_flush(void);                                     /* wait for TC */
static uint32_t board_millis(void);

static const launchcore_lcrp_port_t port = {
    .read_byte = uart_read_byte,
    .write = uart_write,
    .now_ms = board_millis,
    .flush = uart_flush,
    .feed_watchdog = platform_feed_watchdog,
    .system_reset = platform_system_reset,
};

const launchcore_lcrp_port_t *launchcore_lcrp_board_port(void)
{
    uart_init();
    return &port;
}

bool platform_recovery_requested(void)
{
    return launchcore_lcrp_listen_after_reset();  /* optional window */
}
```

and `provision.c` (plus `provision_install.c` unless `LAUNCHCORE_LCRP_PROVISION=0`),
and build every LaunchCore source with `LAUNCHCORE_RECOVERY_LCRP=1` (compiler
definition or `LAUNCHCORE_CONFIG_FILE`). Then `recovery_lcrp.c` provides
`launchcore_recovery_run()` and `recovery.c` (still useful for
`launchcore_recovery_handle_command()`) drops its stub. `launchcore_lcrp_board_port()`
is called once, on first use.

Hook contract:

- `read_byte(byte, timeout_ms)` returns true with one received byte, or false
  if none arrived within `timeout_ms` (at most `LAUNCHCORE_LCRP_POLL_MS`).
  Returning false immediately is valid, so a non-blocking RX register or FIFO
  poll is enough. Clear UART overrun/framing errors here.
- `write(data, len)` transmits (may block until queued). `flush` is optional
  and should block until the last byte has left the shifter.
- `now_ms()` is a free-running millisecond counter; wraparound is handled.
- `feed_watchdog` is optional and is called between reads and while waiting.
- `system_reset` is required. If it returns (host tests),
  `launchcore_lcrp_serve()` returns.

A board that keeps its own `launchcore_recovery_run()` (for example to serve
LCRP and another protocol) leaves `LAUNCHCORE_RECOVERY_LCRP` at 0 and drives
the core directly:

```c
static launchcore_lcrp_t lcrp;
launchcore_lcrp_init(&lcrp, &port);
if (launchcore_lcrp_listen(&lcrp, 300u)) { /* host claimed recovery */ }
launchcore_lcrp_serve(&lcrp);              /* or loop on launchcore_lcrp_poll() */
```

The `launchcore_recovery_run()` stub and `launchcore_recovery_handle_command()`
in `recovery.c` are weak, so such a board can still compile `recovery.c`.

## Configuration

All are `#ifndef` defaults in `launchcore/recovery_lcrp.h` (which includes
`launchcore/config.h`, so `LAUNCHCORE_CONFIG_FILE` overrides work):

| Macro | Default | Meaning |
| --- | --- | --- |
| `LAUNCHCORE_RECOVERY_LCRP` | `0` | `1`: `recovery_lcrp.c` provides `launchcore_recovery_run()` and `launchcore_lcrp_listen_after_reset()` over `launchcore_lcrp_board_port()`; `recovery.c` drops its stub. |
| `LAUNCHCORE_LCRP_LISTEN_WINDOW_MS` | `300u` | Window used by `launchcore_lcrp_listen_after_reset()`. |
| `LAUNCHCORE_LCRP_WRITE_ALIGN` | `8u` | DATA offset / non-final length granularity (storage program size). The host tool sends multiples of 16. |
| `LAUNCHCORE_LCRP_FRAME_TIMEOUT_MS` | `1000u` | Time allowed for the rest of a frame after its magic; `0` waits forever. |
| `LAUNCHCORE_LCRP_BEGIN_RESTARTS` | `1` | BEGIN during an install aborts and restarts it; `0` answers bad state instead. |
| `LAUNCHCORE_LCRP_RESET_DELAY_MS` | `20u` | Pause between the final response and the reset. |
| `LAUNCHCORE_LCRP_POLL_MS` | `10u` | Longest single `read_byte()` wait. |
| `LAUNCHCORE_LCRP_PROVISION` | `1` | Serve PROV_* (needs `provision.c`, `provision_install.c` and a `provision_size` in the layout); `0` answers them with 1. |
| `LAUNCHCORE_PROVISION_MAX_SIZE` | `1024u` | Largest provisioning blob; the LCRP instance holds this many bytes plus 48. |

Cost (arm-none-eabi-gcc `-Os`, Cortex-M4/M7/M33): about 1.8 KiB of code for
the core (revision 1 was 1.0 KiB), plus `provision.c` (1.0 KiB) and
`provision_install.c` (0.5 KiB); RAM about 300 bytes plus the provisioning
buffer (`LAUNCHCORE_PROVISION_MAX_SIZE` + 48). Nothing when the file is not
compiled.

## Host tool

```sh
python3 tools/launchcore_recover.py /dev/ttyACM0 app.slotA.launchcore.img \
    --slot-base 0x08010000 --wait-for-bootloader 30
python3 tools/launchcore_recover.py /dev/ttyACM0 --info
python3 tools/launchcore_recover.py /dev/ttyACM0 --caps
python3 tools/launchcore_recover.py /dev/ttyACM0 app.img --provision board.lcprov   # stays, provisions, resets
python3 tools/launchcore_recover.py /dev/ttyACM0 --provision-status
```

For factory flashing use `tools/launchcore_flash.py` ([flashing.md](flashing.md)),
which runs the SWD stage, these LCRP steps and the checks between them.

The tool validates the image (header CRC, payload CRC32 and SHA-256, and with
`--slot-base` the slot) before opening the port, sends INFO, BEGIN, DATA in
256-byte chunks and FINISH, and sends ABORT if anything fails. pyserial is
imported only when a real port is opened. The protocol functions take any
object with `write(bytes)` and `read(n) -> bytes` (returning `b""` on a short
timeout), so tests and other links (sockets, pipes) can reuse them; see
`tests/host/test_launchcore_recover.py` and `tests/host/lcrp_crosscheck.py`.

## Migrating a board

Both existing implementations (ActuatorBoard26 `Bootloader/recovery_transport.c`,
H7-Prototype `Bootloader/recovery_transport.c`) are wire-compatible with this
core. To adopt it:

1. Reduce `recovery_transport.c` to the UART init/deinit, a `read_byte`
   (single RX poll plus error-flag clearing), `write`, `flush` (TC wait) and a
   `launchcore_lcrp_board_port()`; delete the framing, `send_response`,
   `clear_recovery_request` and the `launchcore_recovery_run()` loop.
2. Add `recovery_lcrp.c` (and, if the text commands are wanted, `recovery.c`)
   to the bootloader sources and define `LAUNCHCORE_RECOVERY_LCRP=1`.
3. Set `LAUNCHCORE_LCRP_WRITE_ALIGN` to the board's program granularity
   (8 on STM32G4 internal flash, 16 on the H7 HyperFlash port).
4. Boards with a listen window call `launchcore_lcrp_listen_after_reset()`
   from `platform_recovery_requested()`; boards without one keep returning false.
5. Delete the board copy of `tools/launchcore_recover.py` and its framing
   tests; run LaunchCore's tool with `--slot-base <slot A base>`.

Behaviour differences from the board copies, all wire-compatible:

- Frames truncated for more than `LAUNCHCORE_LCRP_FRAME_TIMEOUT_MS` are
  dropped (both boards waited forever); set it to 0 to keep the old behaviour.
- ActuatorBoard26 answered BEGIN during an active install with bad state; the
  core restarts the install (H7 behaviour). Set
  `LAUNCHCORE_LCRP_BEGIN_RESTARTS=0` for the old answer.
- ActuatorBoard26 had no early slot-base check (a slot-B image failed at
  FINISH with bad image); the core refuses it at the first DATA with bad
  argument, as H7 did. H7 checked only when the first chunk held a full image
  header; the core checks whenever the chunk covers `slot_base_addr`.
- ActuatorBoard26 always rewrote the metadata after FINISH to clear the
  recovery request; the core skips that write when the flag is already clear
  (H7 behaviour).
- ActuatorBoard26 reset right after the TC flag; the core also waits 20 ms
  (H7 behaviour), configurable with `LAUNCHCORE_LCRP_RESET_DELAY_MS`.
- The H7 tool's slot-A base was hard-coded; LaunchCore's tool takes
  `--slot-base` and otherwise relies on the bootloader's check.
