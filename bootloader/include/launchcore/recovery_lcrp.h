#pragma once

/*
 * LCRP: the binary LaunchCore recovery protocol (docs/recovery_protocol.md).
 *
 * bootloader/src/recovery_lcrp.c implements framing, commands and the install
 * state machine on top of launchcore_recovery_install_*(). A board supplies
 * only a byte transport (launchcore_lcrp_port_t). Host tool:
 * tools/launchcore_recover.py.
 *
 * Opt-in: compile recovery_lcrp.c. With LAUNCHCORE_RECOVERY_LCRP set to 1 it
 * also provides launchcore_recovery_run() and launchcore_lcrp_listen_after_reset()
 * over the board's launchcore_lcrp_board_port(), and recovery.c drops its empty
 * launchcore_recovery_run() stub.
 */

#include "launchcore/config.h"
#include "launchcore/provision.h"
#include "launchcore/recovery.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Provide launchcore_recovery_run() and launchcore_lcrp_listen_after_reset()
 * from recovery_lcrp.c using launchcore_lcrp_board_port(). Use the same value
 * for recovery.c and recovery_lcrp.c. */
#ifndef LAUNCHCORE_RECOVERY_LCRP
#define LAUNCHCORE_RECOVERY_LCRP 0
#endif

/* How long launchcore_lcrp_listen_after_reset() waits for a host INFO. */
#ifndef LAUNCHCORE_LCRP_LISTEN_WINDOW_MS
#define LAUNCHCORE_LCRP_LISTEN_WINDOW_MS 300u
#endif

/* DATA offsets and every non-final DATA length must be a multiple of this
 * (the storage driver's program granularity). ActuatorBoard26 used 8, the H7
 * prototype 16. The host tool always sends multiples of 16. */
#ifndef LAUNCHCORE_LCRP_WRITE_ALIGN
#define LAUNCHCORE_LCRP_WRITE_ALIGN 8u
#endif

/* Once a frame's magic has been seen, the rest of the frame must arrive within
 * this many milliseconds or the partial frame is dropped and the receiver
 * hunts for the next magic. 0 waits forever (the original board behaviour). */
#ifndef LAUNCHCORE_LCRP_FRAME_TIMEOUT_MS
#define LAUNCHCORE_LCRP_FRAME_TIMEOUT_MS 1000u
#endif

/* Non-zero: BEGIN while an install is active aborts it and starts over, so a
 * host can retry after a failed upload without a reset. Zero: such a BEGIN
 * answers LAUNCHCORE_RECOVERY_ERR_BAD_STATE (original ActuatorBoard26). */
#ifndef LAUNCHCORE_LCRP_BEGIN_RESTARTS
#define LAUNCHCORE_LCRP_BEGIN_RESTARTS 1
#endif

/* Delay between the last response byte leaving (after port->flush) and
 * port->system_reset, so USB bridges can forward it to the host. */
#ifndef LAUNCHCORE_LCRP_RESET_DELAY_MS
#define LAUNCHCORE_LCRP_RESET_DELAY_MS 20u
#endif

/* Longest single read_byte() wait; the watchdog is fed between waits. */
#ifndef LAUNCHCORE_LCRP_POLL_MS
#define LAUNCHCORE_LCRP_POLL_MS 10u
#endif

/* 1: serve PROV_BEGIN/PROV_DATA/PROV_COMMIT/PROV_STATUS (provisioning
 * record, launchcore/provision.h); needs provision.c and provision_install.c
 * and costs LAUNCHCORE_PROVISION_MAX_SIZE + 48 bytes of RAM in the LCRP
 * instance. 0: those opcodes answer "unknown command". */
#ifndef LAUNCHCORE_LCRP_PROVISION
#define LAUNCHCORE_LCRP_PROVISION 1
#endif

/* Wire constants. All fields are little endian. */
#define LAUNCHCORE_LCRP_MAGIC 0x5052434Cu /* "LCRP" on the wire */
#define LAUNCHCORE_LCRP_VERSION 1u     /* frame format; unchanged by revision 2 */
#define LAUNCHCORE_LCRP_REVISION 2u    /* command set, reported by CAPS */
#define LAUNCHCORE_LCRP_HEADER_SIZE 16u
#define LAUNCHCORE_LCRP_CRC_OFFSET 12u
#define LAUNCHCORE_LCRP_MAX_PAYLOAD 256u
#define LAUNCHCORE_LCRP_RESPONSE_FLAG 0x80u
#define LAUNCHCORE_LCRP_RESPONSE_PAYLOAD_SIZE 8u
/* Longest response payload (CAPS). */
#define LAUNCHCORE_LCRP_RESPONSE_MAX_PAYLOAD (LAUNCHCORE_LCRP_RESPONSE_PAYLOAD_SIZE + 52u)
#define LAUNCHCORE_LCRP_WAIT_FOREVER UINT32_MAX

enum {
    LAUNCHCORE_LCRP_OP_INFO = 1u,
    LAUNCHCORE_LCRP_OP_BEGIN = 2u,
    LAUNCHCORE_LCRP_OP_DATA = 3u,
    LAUNCHCORE_LCRP_OP_FINISH = 4u,
    LAUNCHCORE_LCRP_OP_ABORT = 5u,
    LAUNCHCORE_LCRP_OP_RESET = 6u,
    /* Revision 2. Old bootloaders answer these with status 1 (unknown). */
    LAUNCHCORE_LCRP_OP_CAPS = 7u,
    LAUNCHCORE_LCRP_OP_PROV_BEGIN = 8u,
    LAUNCHCORE_LCRP_OP_PROV_DATA = 9u,
    LAUNCHCORE_LCRP_OP_PROV_COMMIT = 10u,
    LAUNCHCORE_LCRP_OP_PROV_STATUS = 11u,
};

/* FINISH offset bit 0 (revision 2): stay in recovery after a successful
 * install instead of resetting, so the host can provision before RESET. */
#define LAUNCHCORE_LCRP_FINISH_STAY 1u

/* CAPS feature bits. */
#define LAUNCHCORE_LCRP_FEATURE_PROVISION (1u << 0)
#define LAUNCHCORE_LCRP_FEATURE_FINISH_STAY (1u << 1)
#define LAUNCHCORE_LCRP_FEATURE_DEVICE_UID (1u << 2)

/* Board transport. All hooks take no context: a bootloader has one link. */
typedef struct {
    /* Store one received byte and return true, or return false if none
     * arrived within timeout_ms (never more than LAUNCHCORE_LCRP_POLL_MS).
     * Returning false early is fine: a non-blocking FIFO poll is a valid
     * implementation. Clear UART error flags here. Required. */
    bool (*read_byte)(uint8_t *byte, uint32_t timeout_ms);
    /* Transmit len bytes; may block until they are queued. Required. */
    void (*write)(const uint8_t *data, size_t len);
    /* Free-running millisecond counter; wraps. Required. */
    uint32_t (*now_ms)(void);
    /* Block until written bytes have left the transmitter (e.g. UART TC).
     * Optional. */
    void (*flush)(void);
    /* Called between reads and while waiting. Optional; typically
     * platform_feed_watchdog. */
    void (*feed_watchdog)(void);
    /* Reset after FINISH or RESET. Required; typically platform_system_reset.
     * If it returns (host tests), launchcore_lcrp_serve() returns. */
    void (*system_reset)(void);
} launchcore_lcrp_port_t;

typedef struct {
    uint8_t opcode;
    uint16_t length;
    uint32_t offset;
} launchcore_lcrp_frame_t;

typedef struct {
    const launchcore_lcrp_port_t *port;
    uint32_t expected_offset;
    uint32_t declared_size;
    bool install_active;
    bool have_pending;
    launchcore_lcrp_frame_t pending;
    uint8_t payload[LAUNCHCORE_LCRP_MAX_PAYLOAD];
#if LAUNCHCORE_LCRP_PROVISION
    bool provision_active;
    uint32_t provision_size;
    uint32_t provision_offset;
    uint8_t provision[LAUNCHCORE_PROVISION_PREFIX + LAUNCHCORE_PROVISION_MAX_SIZE + LAUNCHCORE_PROVISION_WRITE_ALIGN];
#endif
} launchcore_lcrp_t;

typedef enum {
    LAUNCHCORE_LCRP_IDLE = 0,      /* no valid frame before the timeout */
    LAUNCHCORE_LCRP_HANDLED,       /* one frame answered */
    LAUNCHCORE_LCRP_RESET_PENDING, /* answered; the protocol wants a reset */
} launchcore_lcrp_result_t;

void launchcore_lcrp_init(launchcore_lcrp_t *lcrp, const launchcore_lcrp_port_t *port);

/* Wait up to window_ms for a valid INFO frame. Returns true if a host claimed
 * recovery; that INFO is answered by the next poll/serve. A valid frame with
 * another opcode ends the window with false. */
bool launchcore_lcrp_listen(launchcore_lcrp_t *lcrp, uint32_t window_ms);

/* Receive one valid frame (waiting up to timeout_ms, or
 * LAUNCHCORE_LCRP_WAIT_FOREVER), execute it and send its response. Invalid,
 * truncated or oversized frames are dropped silently. Does not reset. */
launchcore_lcrp_result_t launchcore_lcrp_poll(launchcore_lcrp_t *lcrp, uint32_t timeout_ms);

/* Serve frames forever; after FINISH or RESET flush, wait
 * LAUNCHCORE_LCRP_RESET_DELAY_MS and call port->system_reset. */
void launchcore_lcrp_serve(launchcore_lcrp_t *lcrp);

/* Encode a response frame (header + 8-byte payload) into out. */
void launchcore_lcrp_encode_response(uint8_t out[LAUNCHCORE_LCRP_HEADER_SIZE + LAUNCHCORE_LCRP_RESPONSE_PAYLOAD_SIZE],
    uint8_t opcode, uint32_t status, uint32_t expected_offset, uint32_t slot_size);

/* Same, followed by extra_len (at most 52) bytes of opcode-specific payload.
 * Returns the frame length. */
size_t launchcore_lcrp_encode_response_ex(uint8_t out[LAUNCHCORE_LCRP_HEADER_SIZE + LAUNCHCORE_LCRP_RESPONSE_MAX_PAYLOAD],
    uint8_t opcode, uint32_t status, uint32_t expected_offset, uint32_t slot_size,
    const uint8_t *extra, size_t extra_len);

#if LAUNCHCORE_RECOVERY_LCRP
/* Board hook: the recovery link used by the functions below. */
const launchcore_lcrp_port_t *launchcore_lcrp_board_port(void);

/* Listen LAUNCHCORE_LCRP_LISTEN_WINDOW_MS once per boot; later calls return
 * the first answer. Call it from platform_recovery_requested(). */
bool launchcore_lcrp_listen_after_reset(void);
#endif
