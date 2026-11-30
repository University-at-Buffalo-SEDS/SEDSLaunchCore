/*
 * Host LCRP device for tests/host/test_launchcore_recover.py: the real
 * recovery_lcrp.c core over stdin/stdout, backed by the RAM mock storage.
 *
 *   lcrp_pipe_device [--listen]
 *
 * --listen first runs the post-reset window and exits with status 3 if no
 * host INFO arrived in it. A FINISH or RESET exits with status 0 after the
 * response, printing "reset pending_slot=<n>" on stderr. EOF on stdin exits 4.
 */
#define _POSIX_C_SOURCE 200809L
#include "launchcore/metadata.h"
#include "launchcore/recovery_lcrp.h"
#include "launchcore/storage.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static bool pipe_read_byte(uint8_t *byte, uint32_t timeout_ms)
{
    struct pollfd fd = {.fd = STDIN_FILENO, .events = POLLIN};
    int ready = poll(&fd, 1, (int)timeout_ms);
    if (ready <= 0) return false;
    ssize_t n = read(STDIN_FILENO, byte, 1);
    if (n == 1) return true;
    if (n < 0 && errno == EINTR) return false;
    exit(4);
}

static void pipe_write(const uint8_t *data, size_t len)
{
    while (len > 0u) {
        ssize_t n = write(STDOUT_FILENO, data, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            exit(5);
        }
        data += n;
        len -= (size_t)n;
    }
}

static uint32_t pipe_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

static void pipe_reset(void)
{
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    (void)launchcore_metadata_read_latest(&md);
    fprintf(stderr, "reset pending_slot=%u\n", (unsigned int)md.pending_slot);
    exit(0);
}

static const launchcore_lcrp_port_t pipe_port = {
    .read_byte = pipe_read_byte,
    .write = pipe_write,
    .now_ms = pipe_now_ms,
    .system_reset = pipe_reset,
};

const launchcore_lcrp_port_t *launchcore_lcrp_board_port(void)
{
    return &pipe_port;
}

int main(int argc, char **argv)
{
    if (launchcore_storage_init() != LAUNCHCORE_STORAGE_OK) return 2;
    if (argc > 1 && strcmp(argv[1], "--listen") == 0 && !launchcore_lcrp_listen_after_reset()) return 3;
    launchcore_recovery_run();
    return 6;
}
