/*
 * LCRP protocol core driven through a fake byte transport with a simulated
 * millisecond clock. Built with LAUNCHCORE_RECOVERY_LCRP=1 against
 * launchcore_core, whose recovery.c keeps its weak launchcore_recovery_run()
 * stub: the strong definition from recovery_lcrp.c must win.
 *
 * argv[1]: tests/fixtures/lcrp_golden.txt
 */
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/recovery_lcrp.h"
#include "launchcore/storage.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ fake port */

#define RX_CAP 65536u
#define TX_CAP 65536u

static struct {
    uint8_t byte;
    uint32_t at;
} rx[RX_CAP];
static size_t rx_head, rx_tail;
static uint8_t tx[TX_CAP];
static size_t tx_len;
static uint32_t clock_ms;
static unsigned int feeds, flushes, resets;
static uint32_t reset_at, last_write_at;
static bool feed_ticks; /* each watchdog feed advances the clock 1 ms */

#if LAUNCHCORE_THERMAL
/* Built a second time with LAUNCHCORE_THERMAL=1: the order of link calls. */
static char link_log[2048];
static size_t link_log_len;
static void link_log_put(char c)
{
    if (link_log_len + 1u < sizeof(link_log)) link_log[link_log_len++] = c;
}
void launchcore_thermal_boot_link_active(void) { link_log_put('A'); }
void launchcore_thermal_boot_link_quiet(void) { link_log_put('Q'); }
#define LINK_LOG(c) link_log_put(c)
#else
#define LINK_LOG(c) ((void)0)
#endif

static bool fake_read_byte(uint8_t *byte, uint32_t timeout_ms)
{
    assert(timeout_ms <= LAUNCHCORE_LCRP_POLL_MS);
    if (rx_head != rx_tail && (int32_t)(rx[rx_head].at - clock_ms) <= 0) {
        *byte = rx[rx_head++].byte;
        return true;
    }
    if (rx_head != rx_tail && (int32_t)(rx[rx_head].at - (clock_ms + timeout_ms)) <= 0) {
        clock_ms = rx[rx_head].at;
        *byte = rx[rx_head++].byte;
        return true;
    }
    clock_ms += timeout_ms == 0u ? 0u : timeout_ms;
    return false;
}

static void fake_write(const uint8_t *data, size_t len)
{
    assert(tx_len + len <= TX_CAP);
    LINK_LOG('W');
    memcpy(&tx[tx_len], data, len);
    tx_len += len;
    last_write_at = clock_ms;
}

static uint32_t fake_now(void)
{
    return clock_ms;
}


static void fake_flush(void) { ++flushes; LINK_LOG('L'); }
static void fake_feed(void)
{
    LINK_LOG('F');
    ++feeds;
    if (feed_ticks) ++clock_ms;
}
static void fake_reset(void)
{
    ++resets;
    reset_at = clock_ms;
}

static const launchcore_lcrp_port_t port = {
    .read_byte = fake_read_byte,
    .write = fake_write,
    .now_ms = fake_now,
    .flush = fake_flush,
    .feed_watchdog = fake_feed,
    .system_reset = fake_reset,
};

const launchcore_lcrp_port_t *launchcore_lcrp_board_port(void)
{
    return &port;
}

static void rx_push_at(uint32_t at, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        assert(rx_tail < RX_CAP);
        rx[rx_tail].byte = data[i];
        rx[rx_tail].at = at;
        ++rx_tail;
    }
}

static void rx_push(const uint8_t *data, size_t len)
{
    rx_push_at(clock_ms, data, len);
}

static void reset_port(void)
{
    rx_head = rx_tail = 0u;
    tx_len = 0u;
}

/* ------------------------------------------------------------ helpers */

static size_t frame(uint8_t *out, uint8_t opcode, uint32_t offset, const void *payload, uint16_t length)
{
    out[0] = 'L'; out[1] = 'C'; out[2] = 'R'; out[3] = 'P';
    out[4] = LAUNCHCORE_LCRP_VERSION;
    out[5] = opcode;
    out[6] = (uint8_t)length;
    out[7] = (uint8_t)(length >> 8);
    for (int i = 0; i < 4; ++i) out[8 + i] = (uint8_t)(offset >> (8 * i));
    if (length != 0u) memcpy(&out[16], payload, length);
    uint32_t crc = launchcore_crc32_update(launchcore_crc32(out, 12u), &out[16], length);
    for (int i = 0; i < 4; ++i) out[12 + i] = (uint8_t)(crc >> (8 * i));
    return 16u + length;
}

static void send(uint8_t opcode, uint32_t offset, const void *payload, uint16_t length)
{
    uint8_t buf[16 + 300];
    rx_push(buf, frame(buf, opcode, offset, payload, length));
}

typedef struct {
    uint8_t opcode;
    uint32_t status;
    uint32_t expected;
    uint32_t slot_size;
} response_t;

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Pop one response from tx and check its framing. */
static response_t take_response(void)
{
    assert(tx_len >= 24u);
    uint8_t expect[24];
    response_t r = {tx[5], le32(&tx[8]), le32(&tx[16]), le32(&tx[20])};
    assert(le32(&tx[0]) == LAUNCHCORE_LCRP_MAGIC && tx[4] == 1u && tx[6] == 8u && tx[7] == 0u);
    launchcore_lcrp_encode_response(expect, (uint8_t)(r.opcode & 0x7Fu), r.status, r.expected, r.slot_size);
    assert(memcmp(expect, tx, 24u) == 0);
    assert(le32(&tx[12]) == launchcore_crc32_update(launchcore_crc32(tx, 12u), &tx[16], 8u));
    memmove(tx, &tx[24], tx_len - 24u);
    tx_len -= 24u;
    return r;
}

static response_t transact(launchcore_lcrp_t *lcrp, uint8_t opcode, uint32_t offset, const void *payload,
    uint16_t length, launchcore_lcrp_result_t expected_result)
{
    send(opcode, offset, payload, length);
    assert(launchcore_lcrp_poll(lcrp, 1000u) == expected_result);
    response_t r = take_response();
    assert(r.opcode == (opcode | 0x80u));
    assert(tx_len == 0u);
    return r;
}

static size_t hex_decode(const char *hex, uint8_t *out, size_t cap)
{
    size_t n = 0u;
    while (hex[0] != '\0' && hex[1] != '\0') {
        unsigned int value;
        assert(sscanf(hex, "%2x", &value) == 1);
        assert(n < cap);
        out[n++] = (uint8_t)value;
        hex += 2;
    }
    return n;
}

#define IMAGE_PAYLOAD 3001u
static uint8_t image[sizeof(launchcore_image_header_t) + IMAGE_PAYLOAD];

static size_t build_image(uint32_t slot_base)
{
    uint8_t *payload = &image[sizeof(launchcore_image_header_t)];
    for (size_t i = 0; i < IMAGE_PAYLOAD; ++i) payload[i] = (uint8_t)(i * 31u + 7u);
    launchcore_image_header_t header;
    memset(&header, 0, sizeof(header));
    header.magic = LAUNCHCORE_IMAGE_MAGIC;
    header.header_version = LAUNCHCORE_IMAGE_HEADER_VERSION;
    header.header_size = sizeof(header);
    header.image_size = IMAGE_PAYLOAD;
    header.image_crc32 = launchcore_crc32(payload, IMAGE_PAYLOAD);
    launchcore_sha256(payload, IMAGE_PAYLOAD, header.image_sha256);
    header.version_major = 2u;
    header.image_flags = LAUNCHCORE_IMAGE_FLAG_APPLICATION;
    header.slot_base_addr = slot_base;
    header.vector_table_addr = slot_base + sizeof(header);
    header.entry_addr = slot_base + sizeof(header) + 1u;
    header.header_crc32 = launchcore_image_header_crc(&header);
    memcpy(image, &header, sizeof(header));
    return sizeof(image);
}

static void set_recovery_requested(void)
{
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    (void)launchcore_metadata_read_latest(&md);
    md.flags |= LAUNCHCORE_METADATA_FLAG_RECOVERY_REQUESTED;
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
}

static launchcore_metadata_t read_metadata(void)
{
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    return md;
}

/* ------------------------------------------------------------ tests */

static void test_golden_conversation(const char *path)
{
    FILE *file = fopen(path, "r");
    assert(file != NULL);
    launchcore_lcrp_t lcrp;
    launchcore_lcrp_init(&lcrp, &port);
    reset_port();
    char line[2048];
    unsigned int exchanges = 0u;
    while (fgets(line, sizeof(line), file) != NULL) {
        if (line[0] == '#' || line[0] == '\n') continue;
        char name[64], req_hex[1024], resp_hex[128];
        assert(sscanf(line, "%63s %1023s %127s", name, req_hex, resp_hex) == 3);
        uint8_t request[512], response[64];
        size_t request_len = hex_decode(req_hex, request, sizeof(request));
        size_t response_len = hex_decode(resp_hex, response, sizeof(response));
        assert(response_len == 24u);

        /* Our own encoder must agree with the reference request bytes. */
        uint8_t mine[512];
        assert(frame(mine, request[5], le32(&request[8]), &request[16], (uint16_t)(request_len - 16u)) == request_len);
        assert(memcmp(mine, request, request_len) == 0);

        rx_push(request, request_len);
        launchcore_lcrp_result_t result = launchcore_lcrp_poll(&lcrp, 100u);
        assert(result == (strcmp(name, "reset") == 0 ? LAUNCHCORE_LCRP_RESET_PENDING : LAUNCHCORE_LCRP_HANDLED));
        if (tx_len != 24u || memcmp(tx, response, 24u) != 0) {
            fprintf(stderr, "golden exchange %s: response mismatch\n", name);
            abort();
        }
        tx_len = 0u;
        ++exchanges;
    }
    fclose(file);
    assert(exchanges == 10u);
    /* begin_0x40 left the core install open. */
    assert(launchcore_recovery_install_abort() == LAUNCHCORE_RECOVERY_OK);
}

static void test_framing_robustness(void)
{
    launchcore_lcrp_t lcrp;
    launchcore_lcrp_init(&lcrp, &port);
    reset_port();
    uint8_t buf[16 + 300];

    /* Noise, including a partial magic, before a valid frame. */
    static const uint8_t noise[] = "app log\r\nLC\x00LCR";
    rx_push(noise, sizeof(noise) - 1u);
    send(LAUNCHCORE_LCRP_OP_INFO, 0u, NULL, 0u);
    assert(launchcore_lcrp_poll(&lcrp, 100u) == LAUNCHCORE_LCRP_HANDLED);
    assert(take_response().status == LAUNCHCORE_RECOVERY_OK);

    /* Bad CRC: dropped without an answer; the next frame is answered. */
    size_t n = frame(buf, LAUNCHCORE_LCRP_OP_INFO, 0u, NULL, 0u);
    buf[12] ^= 1u;
    rx_push(buf, n);
    assert(launchcore_lcrp_poll(&lcrp, 50u) == LAUNCHCORE_LCRP_IDLE);
    assert(tx_len == 0u);
    n = frame(buf, LAUNCHCORE_LCRP_OP_DATA, 0u, "abcdefgh", 8u);
    buf[n - 1] ^= 0x80u; /* payload corruption */
    rx_push(buf, n);
    send(LAUNCHCORE_LCRP_OP_INFO, 0u, NULL, 0u);
    assert(launchcore_lcrp_poll(&lcrp, 100u) == LAUNCHCORE_LCRP_HANDLED);
    assert(take_response().opcode == 0x81u && tx_len == 0u);

    /* Unsupported version. */
    n = frame(buf, LAUNCHCORE_LCRP_OP_INFO, 0u, NULL, 0u);
    buf[4] = 2u;
    uint32_t crc = launchcore_crc32(buf, 12u);
    for (int i = 0; i < 4; ++i) buf[12 + i] = (uint8_t)(crc >> (8 * i));
    rx_push(buf, n);
    assert(launchcore_lcrp_poll(&lcrp, 50u) == LAUNCHCORE_LCRP_IDLE && tx_len == 0u);

    /* Oversized length: header dropped, scanning resumes after it. */
    uint8_t big[300];
    memset(big, 0x11, sizeof(big));
    n = frame(buf, LAUNCHCORE_LCRP_OP_DATA, 0u, big, 300u);
    rx_push(buf, 16u);
    send(LAUNCHCORE_LCRP_OP_INFO, 0u, NULL, 0u);
    assert(launchcore_lcrp_poll(&lcrp, 100u) == LAUNCHCORE_LCRP_HANDLED);
    assert(take_response().opcode == 0x81u && tx_len == 0u);

    /* INFO with a payload is an argument error. */
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_INFO, 0u, "x", 1u, LAUNCHCORE_LCRP_HANDLED).status ==
        LAUNCHCORE_RECOVERY_ERR_ARG);
    /* ABORT with nothing active, RESET with a payload. */
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_ABORT, 0u, NULL, 0u, LAUNCHCORE_LCRP_HANDLED).status ==
        LAUNCHCORE_RECOVERY_ERR_BAD_STATE);
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_RESET, 0u, "x", 1u, LAUNCHCORE_LCRP_HANDLED).status ==
        LAUNCHCORE_RECOVERY_ERR_ARG);
    assert(feeds > 0u && flushes > 0u);
}

static void test_truncated_frame_times_out(void)
{
    launchcore_lcrp_t lcrp;
    launchcore_lcrp_init(&lcrp, &port);
    reset_port();
    uint8_t buf[64];
    size_t n = frame(buf, LAUNCHCORE_LCRP_OP_DATA, 0u, "12345678", 8u);

    /* Half a frame, then silence: poll gives up at its own deadline. */
    rx_push(buf, 10u);
    uint32_t start = clock_ms;
    assert(launchcore_lcrp_poll(&lcrp, 200u) == LAUNCHCORE_LCRP_IDLE);
    assert(clock_ms - start >= 200u && clock_ms - start < 200u + LAUNCHCORE_LCRP_POLL_MS + 1u);

    /* A new frame long after the partial one: the stale bytes are dropped
     * once the frame timeout expires, and the new frame parses cleanly. */
    reset_port();
    rx_push(buf, n - 3u);
    uint8_t info[16];
    rx_push_at(clock_ms + LAUNCHCORE_LCRP_FRAME_TIMEOUT_MS + 50u, info, frame(info, LAUNCHCORE_LCRP_OP_INFO, 0u, NULL, 0u));
    start = clock_ms;
    assert(launchcore_lcrp_poll(&lcrp, LAUNCHCORE_LCRP_WAIT_FOREVER) == LAUNCHCORE_LCRP_HANDLED);
    assert(clock_ms - start >= LAUNCHCORE_LCRP_FRAME_TIMEOUT_MS + 50u);
    assert(take_response().opcode == 0x81u && tx_len == 0u);

    /* Bytes of one frame arriving slowly but within the frame timeout. */
    reset_port();
    for (size_t i = 0; i < n; ++i) rx_push_at(clock_ms + 5u * (uint32_t)i, &buf[i], 1u);
    assert(launchcore_lcrp_poll(&lcrp, 1000u) == LAUNCHCORE_LCRP_HANDLED);
    assert(take_response().status == LAUNCHCORE_RECOVERY_ERR_BAD_STATE);
}

static void test_listen_window(void)
{
    launchcore_lcrp_t lcrp;
    uint8_t buf[32];

    /* Silence: the window expires after 300 ms, across a clock wrap. */
    clock_ms = UINT32_MAX - 100u;
    launchcore_lcrp_init(&lcrp, &port);
    reset_port();
    uint32_t start = clock_ms;
    assert(!launchcore_lcrp_listen(&lcrp, LAUNCHCORE_LCRP_LISTEN_WINDOW_MS));
    assert(clock_ms - start >= 300u && clock_ms - start <= 300u + LAUNCHCORE_LCRP_POLL_MS);
    assert(tx_len == 0u);

    /* INFO at 250 ms claims recovery; it is answered by the next poll. */
    launchcore_lcrp_init(&lcrp, &port);
    reset_port();
    rx_push_at(clock_ms + 250u, buf, frame(buf, LAUNCHCORE_LCRP_OP_INFO, 0u, NULL, 0u));
    assert(launchcore_lcrp_listen(&lcrp, 300u));
    assert(tx_len == 0u);
    assert(launchcore_lcrp_poll(&lcrp, 0u) == LAUNCHCORE_LCRP_HANDLED);
    response_t r = take_response();
    assert(r.opcode == 0x81u && r.status == 0u && r.slot_size == launchcore_slot_size(LAUNCHCORE_SLOT_A));

    /* INFO at 350 ms is too late. */
    launchcore_lcrp_init(&lcrp, &port);
    reset_port();
    rx_push_at(clock_ms + 350u, buf, frame(buf, LAUNCHCORE_LCRP_OP_INFO, 0u, NULL, 0u));
    assert(!launchcore_lcrp_listen(&lcrp, 300u));
    assert(launchcore_lcrp_poll(&lcrp, 0u) == LAUNCHCORE_LCRP_IDLE && tx_len == 0u);

    /* A frame that starts inside the window but ends after it does not count. */
    launchcore_lcrp_init(&lcrp, &port);
    reset_port();
    size_t n = frame(buf, LAUNCHCORE_LCRP_OP_INFO, 0u, NULL, 0u);
    rx_push_at(clock_ms + 290u, buf, 8u);
    rx_push_at(clock_ms + 320u, &buf[8], n - 8u);
    assert(!launchcore_lcrp_listen(&lcrp, 300u));

    /* A valid non-INFO frame ends the window without claiming recovery. */
    launchcore_lcrp_init(&lcrp, &port);
    reset_port();
    rx_push_at(clock_ms + 10u, buf, frame(buf, LAUNCHCORE_LCRP_OP_RESET, 0u, NULL, 0u));
    assert(!launchcore_lcrp_listen(&lcrp, 300u));
    clock_ms = 1000u;
}

static void upload(launchcore_lcrp_t *lcrp, size_t size, uint16_t chunk)
{
    response_t r = transact(lcrp, LAUNCHCORE_LCRP_OP_BEGIN, (uint32_t)size, NULL, 0u, LAUNCHCORE_LCRP_HANDLED);
    assert(r.status == LAUNCHCORE_RECOVERY_OK && r.expected == 0u);
    for (size_t offset = 0; offset < size; offset += chunk) {
        uint16_t length = (uint16_t)(size - offset < chunk ? size - offset : chunk);
        r = transact(lcrp, LAUNCHCORE_LCRP_OP_DATA, (uint32_t)offset, &image[offset], length, LAUNCHCORE_LCRP_HANDLED);
        assert(r.status == LAUNCHCORE_RECOVERY_OK && r.expected == offset + length);
    }
}

static void test_install_rules(void)
{
    launchcore_lcrp_t lcrp;
    launchcore_lcrp_init(&lcrp, &port);
    reset_port();
    size_t size = build_image(launchcore_slot_base(LAUNCHCORE_SLOT_A));

    /* Too large for slot A. */
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_BEGIN, launchcore_slot_size(LAUNCHCORE_SLOT_A) + 1u, NULL, 0u,
        LAUNCHCORE_LCRP_HANDLED).status == LAUNCHCORE_RECOVERY_ERR_NO_SPACE);
    /* BEGIN with a payload. */
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_BEGIN, (uint32_t)size, "x", 1u, LAUNCHCORE_LCRP_HANDLED).status ==
        LAUNCHCORE_RECOVERY_ERR_ARG);

    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_BEGIN, (uint32_t)size, NULL, 0u, LAUNCHCORE_LCRP_HANDLED).status == 0u);
    /* Non-final chunk not a multiple of the write alignment. */
    response_t r = transact(&lcrp, LAUNCHCORE_LCRP_OP_DATA, 0u, image, 12u, LAUNCHCORE_LCRP_HANDLED);
    assert(r.status == LAUNCHCORE_RECOVERY_ERR_BAD_STATE && r.expected == 0u);
    /* Out of order. */
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_DATA, 256u, &image[256], 256u, LAUNCHCORE_LCRP_HANDLED).status ==
        LAUNCHCORE_RECOVERY_ERR_BAD_STATE);
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_DATA, 0u, image, 256u, LAUNCHCORE_LCRP_HANDLED).expected == 256u);
    /* Misaligned offset (also not the expected offset). */
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_DATA, 260u, &image[260], 8u, LAUNCHCORE_LCRP_HANDLED).status ==
        LAUNCHCORE_RECOVERY_ERR_BAD_STATE);
    /* FINISH before every byte arrived. */
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_FINISH, 0u, NULL, 0u, LAUNCHCORE_LCRP_HANDLED).status ==
        LAUNCHCORE_RECOVERY_ERR_BAD_STATE);
    /* Next chunk in order. */
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_DATA, 256u, &image[256], 256u, LAUNCHCORE_LCRP_HANDLED).status == 0u);

    /* BEGIN while active restarts the install (LAUNCHCORE_LCRP_BEGIN_RESTARTS). */
    r = transact(&lcrp, LAUNCHCORE_LCRP_OP_BEGIN, (uint32_t)size, NULL, 0u, LAUNCHCORE_LCRP_HANDLED);
    assert(r.status == LAUNCHCORE_RECOVERY_OK && r.expected == 0u);
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_ABORT, 0u, NULL, 0u, LAUNCHCORE_LCRP_HANDLED).status == 0u);
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_DATA, 0u, image, 256u, LAUNCHCORE_LCRP_HANDLED).status ==
        LAUNCHCORE_RECOVERY_ERR_BAD_STATE);
}

static void test_slot_base_mismatch(void)
{
    launchcore_lcrp_t lcrp;
    launchcore_lcrp_init(&lcrp, &port);
    reset_port();
    size_t size = build_image(launchcore_slot_base(LAUNCHCORE_SLOT_B));

    /* First chunk covers slot_base_addr: refused before anything is written. */
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_BEGIN, (uint32_t)size, NULL, 0u, LAUNCHCORE_LCRP_HANDLED).status == 0u);
    response_t r = transact(&lcrp, LAUNCHCORE_LCRP_OP_DATA, 0u, image, 256u, LAUNCHCORE_LCRP_HANDLED);
    assert(r.status == LAUNCHCORE_RECOVERY_ERR_ARG && r.expected == 0u);
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_ABORT, 0u, NULL, 0u, LAUNCHCORE_LCRP_HANDLED).status == 0u);

    /* Chunks too small to see the field: FINISH still rejects the image. */
    upload(&lcrp, size, 64u);
    r = transact(&lcrp, LAUNCHCORE_LCRP_OP_FINISH, 0u, NULL, 0u, LAUNCHCORE_LCRP_HANDLED);
    assert(r.status == LAUNCHCORE_RECOVERY_ERR_BAD_IMAGE);
    launchcore_metadata_t md = read_metadata();
    assert(md.pending_slot == LAUNCHCORE_SLOT_NONE);
    assert(launchcore_metadata_slot_state(&md, LAUNCHCORE_SLOT_A) == LAUNCHCORE_SLOT_BAD);

    /* Corrupted payload byte: FINISH rejects on CRC. */
    size = build_image(launchcore_slot_base(LAUNCHCORE_SLOT_A));
    image[size - 1] ^= 0xFFu;
    upload(&lcrp, size, 256u);
    assert(transact(&lcrp, LAUNCHCORE_LCRP_OP_FINISH, 0u, NULL, 0u, LAUNCHCORE_LCRP_HANDLED).status ==
        LAUNCHCORE_RECOVERY_ERR_BAD_IMAGE);
}

/* Full install through the board singleton: launchcore_recovery_run(). */
static void test_full_install_via_recovery_run(void)
{
    reset_port();
    set_recovery_requested();
    size_t size = build_image(launchcore_slot_base(LAUNCHCORE_SLOT_A));
    uint8_t buf[16 + 256];

    /* Host claims recovery in the post-reset window. */
    rx_push_at(clock_ms + 120u, buf, frame(buf, LAUNCHCORE_LCRP_OP_INFO, 0u, NULL, 0u));
    assert(launchcore_lcrp_listen_after_reset());
    uint32_t before = clock_ms;
    assert(launchcore_lcrp_listen_after_reset()); /* listens once per boot */
    assert(clock_ms == before);

    rx_push(buf, frame(buf, LAUNCHCORE_LCRP_OP_BEGIN, (uint32_t)size, NULL, 0u));
    for (size_t offset = 0; offset < size; offset += 256u) {
        uint16_t length = (uint16_t)(size - offset < 256u ? size - offset : 256u);
        rx_push(buf, frame(buf, LAUNCHCORE_LCRP_OP_DATA, (uint32_t)offset, &image[offset], length));
    }
    rx_push(buf, frame(buf, LAUNCHCORE_LCRP_OP_FINISH, 0u, NULL, 0u));
    unsigned int resets_before = resets;
    feed_ticks = true;
    launchcore_recovery_run();
    feed_ticks = false;
    assert(resets == resets_before + 1u);
    assert(reset_at - last_write_at >= LAUNCHCORE_LCRP_RESET_DELAY_MS);
    assert(rx_head == rx_tail);

    response_t r = take_response();
    assert(r.opcode == 0x81u && r.status == 0u);
    assert(take_response().opcode == 0x82u);
    for (size_t offset = 0; offset < size; offset += 256u) {
        r = take_response();
        assert(r.opcode == 0x83u && r.status == 0u);
        assert(r.expected == (offset + 256u < size ? offset + 256u : size));
    }
    r = take_response();
    assert(r.opcode == 0x84u && r.status == 0u && r.expected == size);
    assert(tx_len == 0u);

    launchcore_metadata_t md = read_metadata();
    assert(md.pending_slot == LAUNCHCORE_SLOT_A);
    assert(launchcore_metadata_slot_state(&md, LAUNCHCORE_SLOT_A) == LAUNCHCORE_SLOT_PENDING);
    assert((md.flags & LAUNCHCORE_METADATA_FLAG_RECOVERY_REQUESTED) == 0u);
    assert(md.slot_a_version == launchcore_image_packed_version((const launchcore_image_header_t *)image));
    uint8_t stored[sizeof(image)];
    assert(launchcore_storage_driver()->read(launchcore_slot_base(LAUNCHCORE_SLOT_A), stored, (uint32_t)size) ==
        LAUNCHCORE_STORAGE_OK);
    assert(memcmp(stored, image, size) == 0);
}

#if LAUNCHCORE_THERMAL
/* Every received byte holds pauses off before the watchdog feed (which runs
 * the thermal poll); the hold ends while the frame is handled and starts
 * again after the response, before the next feed. */
static void test_thermal_link_hold(void)
{
    launchcore_lcrp_t lcrp;
    launchcore_lcrp_init(&lcrp, &port);
    reset_port();
    link_log_len = 0u;
    send(LAUNCHCORE_LCRP_OP_INFO, 0u, NULL, 0u);
    assert(launchcore_lcrp_poll(&lcrp, 1000u) == LAUNCHCORE_LCRP_HANDLED);
    (void)take_response();
    link_log[link_log_len] = '\0';
    size_t i = 0u;
    for (unsigned b = 0u; b < 16u; ++b, i += 2u) assert(link_log[i] == 'A' && link_log[i + 1u] == 'F');
    assert(strcmp(&link_log[i], "QWLAF") == 0);
}
#endif

static void test_reset_delay(void)
{
    launchcore_lcrp_t lcrp;
    launchcore_lcrp_init(&lcrp, &port);
    reset_port();
    send(LAUNCHCORE_LCRP_OP_RESET, 0u, NULL, 0u);
    unsigned int resets_before = resets;
    feed_ticks = true;
    launchcore_lcrp_serve(&lcrp);
    feed_ticks = false;
    assert(resets == resets_before + 1u);
    assert(reset_at - last_write_at >= LAUNCHCORE_LCRP_RESET_DELAY_MS);
    assert(take_response().opcode == 0x86u && tx_len == 0u);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
    clock_ms = 1000u;
    test_golden_conversation(argv[1]);
    test_framing_robustness();
    test_truncated_frame_times_out();
    test_listen_window();
    test_install_rules();
    test_slot_base_mismatch();
    test_full_install_via_recovery_run();
    test_reset_delay();
#if LAUNCHCORE_THERMAL
    test_thermal_link_hold();
#endif
    puts("recovery_lcrp: ok");
    return 0;
}
