/*
 * LCRP recovery protocol core. Wire format and command semantics follow the
 * ActuatorBoard26 and H7 prototype bootloaders; see docs/recovery_protocol.md.
 */
#include "launchcore/recovery_lcrp.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/storage.h"
#include <string.h>

#if LAUNCHCORE_LCRP_WRITE_ALIGN == 0u
#error "LAUNCHCORE_LCRP_WRITE_ALIGN must be non-zero"
#endif

#define LCRP_SLOT_BASE_FIELD offsetof(launchcore_image_header_t, slot_base_addr)

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static bool time_reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

static void feed(const launchcore_lcrp_t *lcrp)
{
    if (lcrp->port->feed_watchdog != NULL) lcrp->port->feed_watchdog();
}

/* One byte, or false once the deadline (if any) has passed. */
static bool read_byte_until(const launchcore_lcrp_t *lcrp, uint8_t *byte, bool use_deadline, uint32_t deadline)
{
    const launchcore_lcrp_port_t *port = lcrp->port;
    for (;;) {
        uint32_t wait = LAUNCHCORE_LCRP_POLL_MS;
        if (use_deadline) {
            uint32_t now = port->now_ms();
            uint32_t left = time_reached(now, deadline) ? 0u : deadline - now;
            if (left < wait) wait = left;
        }
        bool received = port->read_byte(byte, wait);
        feed(lcrp);
        if (received) return true;
        if (use_deadline && time_reached(port->now_ms(), deadline)) return false;
    }
}

static bool read_exact_until(const launchcore_lcrp_t *lcrp, uint8_t *data, uint32_t length,
    bool use_deadline, uint32_t deadline)
{
    while (length-- != 0u) {
        if (!read_byte_until(lcrp, data++, use_deadline, deadline)) return false;
    }
    return true;
}

/* Next CRC-valid version-1 frame; payload lands in lcrp->payload. Returns
 * false only when the caller's deadline passes. */
static bool read_frame(launchcore_lcrp_t *lcrp, launchcore_lcrp_frame_t *frame, bool use_deadline, uint32_t deadline)
{
    uint8_t header[LAUNCHCORE_LCRP_HEADER_SIZE];
    for (;;) {
        uint32_t magic = 0u;
        do {
            uint8_t byte;
            if (!read_byte_until(lcrp, &byte, use_deadline, deadline)) return false;
            magic = (magic >> 8) | ((uint32_t)byte << 24);
        } while (magic != LAUNCHCORE_LCRP_MAGIC);
        put_le32(header, magic);

        bool frame_deadline_used = use_deadline;
        uint32_t frame_deadline = deadline;
#if LAUNCHCORE_LCRP_FRAME_TIMEOUT_MS != 0u
        uint32_t limit = lcrp->port->now_ms() + LAUNCHCORE_LCRP_FRAME_TIMEOUT_MS;
        if (!use_deadline || time_reached(deadline, limit)) frame_deadline = limit;
        frame_deadline_used = true;
#endif
        if (!read_exact_until(lcrp, &header[4], LAUNCHCORE_LCRP_HEADER_SIZE - 4u, frame_deadline_used, frame_deadline)) {
            if (use_deadline && time_reached(lcrp->port->now_ms(), deadline)) return false;
            continue; /* truncated frame: hunt for the next magic */
        }
        uint16_t length = (uint16_t)(header[6] | (header[7] << 8));
        if (length > LAUNCHCORE_LCRP_MAX_PAYLOAD) continue;
        if (!read_exact_until(lcrp, lcrp->payload, length, frame_deadline_used, frame_deadline)) {
            if (use_deadline && time_reached(lcrp->port->now_ms(), deadline)) return false;
            continue;
        }
        uint32_t crc = launchcore_crc32(header, LAUNCHCORE_LCRP_CRC_OFFSET);
        crc = launchcore_crc32_update(crc, lcrp->payload, length);
        if (header[4] != LAUNCHCORE_LCRP_VERSION || get_le32(&header[12]) != crc) continue;
        frame->opcode = header[5];
        frame->length = length;
        frame->offset = get_le32(&header[8]);
        return true;
    }
}

void launchcore_lcrp_encode_response(uint8_t out[LAUNCHCORE_LCRP_HEADER_SIZE + LAUNCHCORE_LCRP_RESPONSE_PAYLOAD_SIZE],
    uint8_t opcode, uint32_t status, uint32_t expected_offset, uint32_t slot_size)
{
    put_le32(&out[0], LAUNCHCORE_LCRP_MAGIC);
    out[4] = LAUNCHCORE_LCRP_VERSION;
    out[5] = (uint8_t)(opcode | LAUNCHCORE_LCRP_RESPONSE_FLAG);
    out[6] = LAUNCHCORE_LCRP_RESPONSE_PAYLOAD_SIZE;
    out[7] = 0u;
    put_le32(&out[8], status);
    put_le32(&out[16], expected_offset);
    put_le32(&out[20], slot_size);
    uint32_t crc = launchcore_crc32(out, LAUNCHCORE_LCRP_CRC_OFFSET);
    crc = launchcore_crc32_update(crc, &out[16], LAUNCHCORE_LCRP_RESPONSE_PAYLOAD_SIZE);
    put_le32(&out[12], crc);
}

static void send_response(const launchcore_lcrp_t *lcrp, uint8_t opcode, launchcore_recovery_status_t status)
{
    uint8_t frame[LAUNCHCORE_LCRP_HEADER_SIZE + LAUNCHCORE_LCRP_RESPONSE_PAYLOAD_SIZE];
    launchcore_lcrp_encode_response(frame, opcode, (uint32_t)status, lcrp->expected_offset,
        launchcore_slot_size(LAUNCHCORE_SLOT_A));
    lcrp->port->write(frame, sizeof(frame));
    if (lcrp->port->flush != NULL) lcrp->port->flush();
    feed(lcrp);
}

static launchcore_recovery_status_t clear_recovery_request(void)
{
    launchcore_metadata_t metadata;
    (void)launchcore_metadata_read_latest(&metadata);
    if ((metadata.flags & LAUNCHCORE_METADATA_FLAG_RECOVERY_REQUESTED) == 0u) return LAUNCHCORE_RECOVERY_OK;
    metadata.flags &= ~LAUNCHCORE_METADATA_FLAG_RECOVERY_REQUESTED;
    return launchcore_metadata_commit(&metadata) == LAUNCHCORE_METADATA_OK ?
        LAUNCHCORE_RECOVERY_OK : LAUNCHCORE_RECOVERY_ERR_STORAGE;
}

static launchcore_recovery_status_t handle_data(launchcore_lcrp_t *lcrp, const launchcore_lcrp_frame_t *frame)
{
    uint32_t offset = frame->offset;
    uint32_t length = frame->length;
    if (!lcrp->install_active || offset != lcrp->expected_offset || length == 0u ||
        (offset % LAUNCHCORE_LCRP_WRITE_ALIGN) != 0u || offset > lcrp->declared_size ||
        length > lcrp->declared_size - offset ||
        (offset + length < lcrp->declared_size && (length % LAUNCHCORE_LCRP_WRITE_ALIGN) != 0u)) {
        return LAUNCHCORE_RECOVERY_ERR_BAD_STATE;
    }
    /* Refuse an image linked for another slot before anything is written. */
    if (offset == 0u && length >= LCRP_SLOT_BASE_FIELD + 4u &&
        get_le32(&lcrp->payload[LCRP_SLOT_BASE_FIELD]) != launchcore_slot_base(LAUNCHCORE_SLOT_A)) {
        return LAUNCHCORE_RECOVERY_ERR_ARG;
    }
    launchcore_recovery_status_t status = launchcore_recovery_install_write(lcrp->payload, length);
    if (status == LAUNCHCORE_RECOVERY_OK) lcrp->expected_offset += length;
    return status;
}

/* Execute one frame; sets *reset when the board must reset after answering. */
static launchcore_recovery_status_t handle_frame(launchcore_lcrp_t *lcrp, const launchcore_lcrp_frame_t *frame, bool *reset)
{
    launchcore_recovery_status_t status = LAUNCHCORE_RECOVERY_ERR_COMMAND;
    *reset = false;
    switch (frame->opcode) {
    case LAUNCHCORE_LCRP_OP_INFO:
        status = frame->length == 0u ? LAUNCHCORE_RECOVERY_OK : LAUNCHCORE_RECOVERY_ERR_ARG;
        break;
    case LAUNCHCORE_LCRP_OP_BEGIN:
        if (frame->length != 0u) {
            status = LAUNCHCORE_RECOVERY_ERR_ARG;
            break;
        }
#if LAUNCHCORE_LCRP_BEGIN_RESTARTS
        if (lcrp->install_active) (void)launchcore_recovery_install_abort();
        lcrp->install_active = false;
#endif
        status = launchcore_recovery_install_begin(frame->offset);
        if (status == LAUNCHCORE_RECOVERY_OK) {
            lcrp->expected_offset = 0u;
            lcrp->declared_size = frame->offset;
            lcrp->install_active = true;
        }
        break;
    case LAUNCHCORE_LCRP_OP_DATA:
        status = handle_data(lcrp, frame);
        break;
    case LAUNCHCORE_LCRP_OP_FINISH:
        status = frame->length == 0u ? launchcore_recovery_install_finish() : LAUNCHCORE_RECOVERY_ERR_ARG;
        if (status == LAUNCHCORE_RECOVERY_OK) {
            lcrp->install_active = false;
            status = clear_recovery_request();
            *reset = status == LAUNCHCORE_RECOVERY_OK;
        }
        break;
    case LAUNCHCORE_LCRP_OP_ABORT:
        status = frame->length == 0u && lcrp->install_active ?
            launchcore_recovery_install_abort() : LAUNCHCORE_RECOVERY_ERR_BAD_STATE;
        if (status == LAUNCHCORE_RECOVERY_OK) lcrp->install_active = false;
        break;
    case LAUNCHCORE_LCRP_OP_RESET:
        status = frame->length == 0u ? LAUNCHCORE_RECOVERY_OK : LAUNCHCORE_RECOVERY_ERR_ARG;
        *reset = status == LAUNCHCORE_RECOVERY_OK;
        break;
    default:
        break;
    }
    return status;
}

void launchcore_lcrp_init(launchcore_lcrp_t *lcrp, const launchcore_lcrp_port_t *port)
{
    memset(lcrp, 0, sizeof(*lcrp));
    lcrp->port = port;
}

bool launchcore_lcrp_listen(launchcore_lcrp_t *lcrp, uint32_t window_ms)
{
    uint32_t deadline = lcrp->port->now_ms() + window_ms;
    launchcore_lcrp_frame_t frame;
    if (!read_frame(lcrp, &frame, true, deadline) || frame.opcode != LAUNCHCORE_LCRP_OP_INFO) return false;
    lcrp->pending = frame;
    lcrp->have_pending = true;
    return true;
}

launchcore_lcrp_result_t launchcore_lcrp_poll(launchcore_lcrp_t *lcrp, uint32_t timeout_ms)
{
    launchcore_lcrp_frame_t frame;
    if (lcrp->have_pending) {
        frame = lcrp->pending;
        lcrp->have_pending = false;
    } else {
        bool use_deadline = timeout_ms != LAUNCHCORE_LCRP_WAIT_FOREVER;
        uint32_t deadline = use_deadline ? lcrp->port->now_ms() + timeout_ms : 0u;
        if (!read_frame(lcrp, &frame, use_deadline, deadline)) return LAUNCHCORE_LCRP_IDLE;
    }
    bool reset;
    launchcore_recovery_status_t status = handle_frame(lcrp, &frame, &reset);
    send_response(lcrp, frame.opcode, status);
    return reset ? LAUNCHCORE_LCRP_RESET_PENDING : LAUNCHCORE_LCRP_HANDLED;
}

void launchcore_lcrp_serve(launchcore_lcrp_t *lcrp)
{
    while (launchcore_lcrp_poll(lcrp, LAUNCHCORE_LCRP_WAIT_FOREVER) != LAUNCHCORE_LCRP_RESET_PENDING) {
    }
    const launchcore_lcrp_port_t *port = lcrp->port;
#if LAUNCHCORE_LCRP_RESET_DELAY_MS != 0u
    uint32_t until = port->now_ms() + LAUNCHCORE_LCRP_RESET_DELAY_MS;
    while (!time_reached(port->now_ms(), until)) feed(lcrp);
#endif
    port->system_reset();
}

#if LAUNCHCORE_RECOVERY_LCRP
static launchcore_lcrp_t board_lcrp;
static bool board_lcrp_ready;
static bool board_listened;
static bool board_claimed;

static launchcore_lcrp_t *board_instance(void)
{
    if (!board_lcrp_ready) {
        launchcore_lcrp_init(&board_lcrp, launchcore_lcrp_board_port());
        board_lcrp_ready = true;
    }
    return &board_lcrp;
}

bool launchcore_lcrp_listen_after_reset(void)
{
    if (!board_listened) {
        board_claimed = launchcore_lcrp_listen(board_instance(), LAUNCHCORE_LCRP_LISTEN_WINDOW_MS);
        board_listened = true;
    }
    return board_claimed;
}

void launchcore_recovery_run(void)
{
    launchcore_lcrp_serve(board_instance());
}
#endif
