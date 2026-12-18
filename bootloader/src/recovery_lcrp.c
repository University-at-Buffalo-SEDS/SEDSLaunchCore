/*
 * LCRP recovery protocol core. Wire format and command semantics follow the
 * ActuatorBoard26 and H7 prototype bootloaders; see docs/recovery_protocol.md.
 */
#include "launchcore/recovery_lcrp.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/provision.h"
#include "launchcore/signing.h"
#include "launchcore/storage.h"
#include "launchcore/thermal.h"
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
#if LAUNCHCORE_THERMAL
        if (received) launchcore_thermal_boot_link_active(); /* no thermal pauses mid-frame */
#endif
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

size_t launchcore_lcrp_encode_response_ex(uint8_t out[LAUNCHCORE_LCRP_HEADER_SIZE + LAUNCHCORE_LCRP_RESPONSE_MAX_PAYLOAD],
    uint8_t opcode, uint32_t status, uint32_t expected_offset, uint32_t slot_size,
    const uint8_t *extra, size_t extra_len)
{
    if (extra == NULL || extra_len > LAUNCHCORE_LCRP_RESPONSE_MAX_PAYLOAD - LAUNCHCORE_LCRP_RESPONSE_PAYLOAD_SIZE) {
        extra_len = 0u;
    }
    size_t payload = LAUNCHCORE_LCRP_RESPONSE_PAYLOAD_SIZE + extra_len;
    put_le32(&out[0], LAUNCHCORE_LCRP_MAGIC);
    out[4] = LAUNCHCORE_LCRP_VERSION;
    out[5] = (uint8_t)(opcode | LAUNCHCORE_LCRP_RESPONSE_FLAG);
    out[6] = (uint8_t)payload;
    out[7] = 0u;
    put_le32(&out[8], status);
    put_le32(&out[16], expected_offset);
    put_le32(&out[20], slot_size);
    if (extra_len != 0u) memcpy(&out[24], extra, extra_len);
    uint32_t crc = launchcore_crc32(out, LAUNCHCORE_LCRP_CRC_OFFSET);
    crc = launchcore_crc32_update(crc, &out[16], payload);
    put_le32(&out[12], crc);
    return LAUNCHCORE_LCRP_HEADER_SIZE + payload;
}

void launchcore_lcrp_encode_response(uint8_t out[LAUNCHCORE_LCRP_HEADER_SIZE + LAUNCHCORE_LCRP_RESPONSE_PAYLOAD_SIZE],
    uint8_t opcode, uint32_t status, uint32_t expected_offset, uint32_t slot_size)
{
    uint8_t frame[LAUNCHCORE_LCRP_HEADER_SIZE + LAUNCHCORE_LCRP_RESPONSE_MAX_PAYLOAD];
    size_t len = launchcore_lcrp_encode_response_ex(frame, opcode, status, expected_offset, slot_size, NULL, 0u);
    memcpy(out, frame, len);
}

typedef struct {
    uint8_t data[LAUNCHCORE_LCRP_RESPONSE_MAX_PAYLOAD - LAUNCHCORE_LCRP_RESPONSE_PAYLOAD_SIZE];
    size_t len;
    uint32_t expected_offset; /* reported instead of the install offset when set */
    bool override_offset;
} lcrp_extra_t;

static void send_response(const launchcore_lcrp_t *lcrp, uint8_t opcode, launchcore_recovery_status_t status,
    const lcrp_extra_t *extra)
{
    uint8_t frame[LAUNCHCORE_LCRP_HEADER_SIZE + LAUNCHCORE_LCRP_RESPONSE_MAX_PAYLOAD];
    size_t len = launchcore_lcrp_encode_response_ex(frame, opcode, (uint32_t)status,
        extra->override_offset ? extra->expected_offset : lcrp->expected_offset,
        launchcore_slot_size(LAUNCHCORE_SLOT_A), extra->data, extra->len);
    lcrp->port->write(frame, len);
    if (lcrp->port->flush != NULL) lcrp->port->flush();
#if LAUNCHCORE_THERMAL
    launchcore_thermal_boot_link_active(); /* the host's next frame comes now */
#endif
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

static void extra_le32(lcrp_extra_t *extra, uint32_t value)
{
    put_le32(&extra->data[extra->len], value);
    extra->len += 4u;
}

static void extra_bytes(lcrp_extra_t *extra, const uint8_t *data, size_t len)
{
    memcpy(&extra->data[extra->len], data, len);
    extra->len += len;
}

/* CAPS (revision 2): what this bootloader is and supports. */
static void fill_caps(lcrp_extra_t *extra)
{
    const launchcore_storage_driver_t *storage = launchcore_storage_driver();
    const launchcore_storage_layout_t *layout = storage != NULL && storage->layout != NULL ? storage->layout() : NULL;
    uint8_t uid[LAUNCHCORE_PROVISION_UID_SIZE];
    memset(uid, 0, sizeof(uid));
    bool have_uid = launchcore_platform_device_uid(uid);
    uint32_t features = LAUNCHCORE_LCRP_FEATURE_FINISH_STAY | (have_uid ? LAUNCHCORE_LCRP_FEATURE_DEVICE_UID : 0u);
#if LAUNCHCORE_LCRP_PROVISION
    if (layout != NULL && layout->provision_size != 0u) features |= LAUNCHCORE_LCRP_FEATURE_PROVISION;
#endif
    uint32_t ids[4] = {0u, 0u, 0u, 0u};
    size_t key_count = launchcore_signing_key_ids(ids, 4u);
    extra_le32(extra, LAUNCHCORE_LCRP_REVISION | (features << 16));
    extra_le32(extra, LAUNCHCORE_BOOTLOADER_VERSION);
    extra_le32(extra, launchcore_slot_base(LAUNCHCORE_SLOT_A));
    extra_le32(extra, LAUNCHCORE_LCRP_WRITE_ALIGN);
    extra_le32(extra, (uint32_t)launchcore_signing_mode() | ((uint32_t)(key_count > 255u ? 255u : key_count) << 8) |
        ((uint32_t)LAUNCHCORE_PROVISION_MAX_SIZE << 16));
    for (size_t i = 0; i < 4u; ++i) extra_le32(extra, ids[i]);
    extra_bytes(extra, uid, sizeof(uid));
}

#if LAUNCHCORE_LCRP_PROVISION
static launchcore_recovery_status_t provision_status(launchcore_provision_status_t status)
{
    switch (status) {
    case LAUNCHCORE_PROVISION_OK: return LAUNCHCORE_RECOVERY_OK;
    case LAUNCHCORE_PROVISION_ERR_FORMAT: return LAUNCHCORE_RECOVERY_ERR_ARG;
    case LAUNCHCORE_PROVISION_ERR_SIGNATURE: return LAUNCHCORE_RECOVERY_ERR_SIGNATURE;
    case LAUNCHCORE_PROVISION_ERR_DEVICE: return LAUNCHCORE_RECOVERY_ERR_DEVICE;
    case LAUNCHCORE_PROVISION_ERR_ROLLBACK: return LAUNCHCORE_RECOVERY_ERR_ROLLBACK;
    case LAUNCHCORE_PROVISION_ERR_STORAGE: return LAUNCHCORE_RECOVERY_ERR_STORAGE;
    case LAUNCHCORE_PROVISION_ERR_UNSUPPORTED: return LAUNCHCORE_RECOVERY_ERR_COMMAND;
    default: return LAUNCHCORE_RECOVERY_ERR_BAD_STATE;
    }
}

/* PROV_STATUS / PROV_COMMIT payload: state (0 none, 1 valid, 2 corrupt,
 * 3 unsupported), sequence, size, key id, SHA-256 of the blob. Never the
 * record itself. */
static void fill_provision_status(lcrp_extra_t *extra)
{
    launchcore_provision_info_t info;
    memset(&info, 0, sizeof(info));
    launchcore_provision_status_t status = launchcore_provision_info(&info);
    uint32_t state = status == LAUNCHCORE_PROVISION_OK ? 1u : status == LAUNCHCORE_PROVISION_ERR_NONE ? 0u :
        status == LAUNCHCORE_PROVISION_ERR_UNSUPPORTED ? 3u : 2u;
    extra_le32(extra, state);
    extra_le32(extra, info.sequence);
    extra_le32(extra, info.blob_size);
    extra_le32(extra, info.key_id);
    extra_bytes(extra, info.sha256, sizeof(info.sha256));
}

static void provision_reset(launchcore_lcrp_t *lcrp)
{
    memset(lcrp->provision, 0, sizeof(lcrp->provision)); /* may hold secrets */
    lcrp->provision_active = false;
    lcrp->provision_size = 0u;
    lcrp->provision_offset = 0u;
}

static launchcore_recovery_status_t handle_provision(launchcore_lcrp_t *lcrp, const launchcore_lcrp_frame_t *frame,
    lcrp_extra_t *extra)
{
    launchcore_recovery_status_t status = LAUNCHCORE_RECOVERY_ERR_BAD_STATE;
    const launchcore_storage_driver_t *storage = launchcore_storage_driver();
    const launchcore_storage_layout_t *layout = storage != NULL && storage->layout != NULL ? storage->layout() : NULL;
    if (layout == NULL || layout->provision_size == 0u) return LAUNCHCORE_RECOVERY_ERR_COMMAND;
    switch (frame->opcode) {
    case LAUNCHCORE_LCRP_OP_PROV_BEGIN:
        provision_reset(lcrp);
        if (frame->length != 0u) {
            status = LAUNCHCORE_RECOVERY_ERR_ARG;
        } else if (frame->offset < LAUNCHCORE_PROVISION_MIN_SIZE || frame->offset > LAUNCHCORE_PROVISION_MAX_SIZE) {
            status = LAUNCHCORE_RECOVERY_ERR_NO_SPACE;
        } else {
            lcrp->provision_active = true;
            lcrp->provision_size = frame->offset;
            status = LAUNCHCORE_RECOVERY_OK;
        }
        break;
    case LAUNCHCORE_LCRP_OP_PROV_DATA:
        if (lcrp->provision_active && frame->length != 0u && frame->offset == lcrp->provision_offset &&
            frame->length <= lcrp->provision_size - lcrp->provision_offset) {
            memcpy(&lcrp->provision[LAUNCHCORE_PROVISION_PREFIX + frame->offset], lcrp->payload, frame->length);
            lcrp->provision_offset += frame->length;
            status = LAUNCHCORE_RECOVERY_OK;
        }
        break;
    case LAUNCHCORE_LCRP_OP_PROV_COMMIT:
        if (frame->length != 0u) {
            status = LAUNCHCORE_RECOVERY_ERR_ARG;
        } else if (lcrp->provision_active && lcrp->provision_offset == lcrp->provision_size) {
            status = provision_status(launchcore_provision_install(lcrp->provision, lcrp->provision_size));
            provision_reset(lcrp);
            fill_provision_status(extra);
        }
        break;
    case LAUNCHCORE_LCRP_OP_PROV_STATUS:
        status = frame->length == 0u ? LAUNCHCORE_RECOVERY_OK : LAUNCHCORE_RECOVERY_ERR_ARG;
        if (status == LAUNCHCORE_RECOVERY_OK) fill_provision_status(extra);
        break;
    default:
        break;
    }
    extra->override_offset = true;
    extra->expected_offset = lcrp->provision_offset;
    return status;
}
#endif

/* Execute one frame; sets *reset when the board must reset after answering. */
static launchcore_recovery_status_t handle_frame(launchcore_lcrp_t *lcrp, const launchcore_lcrp_frame_t *frame, bool *reset,
    lcrp_extra_t *extra)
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
        status = frame->length == 0u && (frame->offset & ~LAUNCHCORE_LCRP_FINISH_STAY) == 0u ?
            launchcore_recovery_install_finish() : LAUNCHCORE_RECOVERY_ERR_ARG;
        if (status == LAUNCHCORE_RECOVERY_OK) {
            lcrp->install_active = false;
            status = clear_recovery_request();
            *reset = status == LAUNCHCORE_RECOVERY_OK && (frame->offset & LAUNCHCORE_LCRP_FINISH_STAY) == 0u;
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
    case LAUNCHCORE_LCRP_OP_CAPS:
        status = frame->length == 0u ? LAUNCHCORE_RECOVERY_OK : LAUNCHCORE_RECOVERY_ERR_ARG;
        if (status == LAUNCHCORE_RECOVERY_OK) fill_caps(extra);
        break;
#if LAUNCHCORE_LCRP_PROVISION
    case LAUNCHCORE_LCRP_OP_PROV_BEGIN:
    case LAUNCHCORE_LCRP_OP_PROV_DATA:
    case LAUNCHCORE_LCRP_OP_PROV_COMMIT:
    case LAUNCHCORE_LCRP_OP_PROV_STATUS:
        status = handle_provision(lcrp, frame, extra);
        break;
#endif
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
    lcrp_extra_t extra;
    memset(&extra, 0, sizeof(extra));
#if LAUNCHCORE_THERMAL
    launchcore_thermal_boot_link_quiet(); /* the host waits: pauses are harmless */
#endif
    launchcore_recovery_status_t status = handle_frame(lcrp, &frame, &reset, &extra);
    send_response(lcrp, frame.opcode, status, &extra);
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
