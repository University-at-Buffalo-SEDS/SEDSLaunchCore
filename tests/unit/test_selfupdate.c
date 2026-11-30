/* Single-bank bootloader self-update sequencing against fake flash ops. */
#include "launchcore/drivers/selfupdate.h"

#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#define BOOT_BASE 0x08000000u
#define BOOT_SIZE 0x4000u /* small bootloader region for the test */
#define STAGE_BASE 0x080A0000u
#define STAGE_SIZE 0x4000u

static uint8_t target[BOOT_SIZE];
static uint32_t image[BOOT_SIZE / 4u];
static uint8_t staged[STAGE_SIZE];

static jmp_buf reset_jump;
static char trace[256];
static unsigned trace_len;
static bool erased, programming;
static unsigned fail_erase_passes, fail_program_passes, corrupt_passes, fail_end_passes;
static unsigned words_programmed, resets;

static void log_op(char c)
{
    if (trace_len + 1u < sizeof(trace)) trace[trace_len++] = c;
}

static bool op_begin(void *ctx) { assert(ctx == target); log_op('B'); return true; }

static bool op_erase(void *ctx)
{
    (void)ctx;
    log_op('E');
    erased = true;
    if (fail_erase_passes) {
        fail_erase_passes--;
        return false;
    }
    memset(target, 0xFF, sizeof(target));
    return true;
}

static void op_program_begin(void *ctx) { (void)ctx; log_op('P'); programming = true; }

static bool op_program_word(void *ctx, uint32_t offset, const uint32_t *words)
{
    (void)ctx;
    assert(programming && offset % 32u == 0u && offset + 32u <= BOOT_SIZE);
    if (fail_program_passes && offset == 64u) {
        fail_program_passes--;
        return false;
    }
    memcpy(&target[offset], words, 32u);
    if (corrupt_passes && offset == 0u) {
        corrupt_passes--;
        target[3] ^= 0x40u;
    }
    words_programmed++;
    return true;
}

static bool op_end(void *ctx)
{
    (void)ctx;
    log_op('L');
    programming = false;
    if (fail_end_passes) {
        fail_end_passes--;
        return false;
    }
    return true;
}

static void op_invalidate(void *ctx) { (void)ctx; log_op('I'); }
static void op_feed(void *ctx) { (void)ctx; log_op('W'); }

static void op_reset(void *ctx)
{
    (void)ctx;
    log_op('R');
    resets++;
    longjmp(reset_jump, 1);
}

static launchcore_selfupdate_ops_t ops = {
    .ctx = target,
    .begin = op_begin,
    .erase = op_erase,
    .program_begin = op_program_begin,
    .program_word = op_program_word,
    .end = op_end,
    .invalidate = op_invalidate,
    .feed_watchdog = op_feed,
    .reset = op_reset,
};

static const launchcore_region_t stack[] = {{0x24000000u, 0x50000u}};

static void make_image(uint32_t size)
{
    memset(staged, 0x00, sizeof(staged));
    const uint32_t sp = 0x24050000u;
    const uint32_t reset = BOOT_BASE + 0x199u;
    memcpy(&staged[0], &sp, 4);
    memcpy(&staged[4], &reset, 4);
    for (uint32_t i = 8u; i < size; ++i) staged[i] = (uint8_t)(i * 13u + 7u);
}

static launchcore_selfupdate_request_t request(uint32_t size)
{
    launchcore_selfupdate_request_t r = {
        .source_addr = STAGE_BASE,
        .source = staged,
        .size = size,
        .staging = {STAGE_BASE, STAGE_SIZE},
        .bootloader = {BOOT_BASE, BOOT_SIZE},
        .stack = stack,
        .stack_count = 1u,
    };
    return r;
}

static launchcore_selfupdate_plan_t new_plan(uint32_t attempts)
{
    launchcore_selfupdate_plan_t p = {
        .target = target,
        .image = image,
        .capacity = BOOT_SIZE,
        .word_bytes = 32u,
        .size = 0u,
        .attempts = attempts,
    };
    return p;
}

static void reset_fakes(void)
{
    memset(target, 0xA5, sizeof(target)); /* old bootloader */
    trace_len = 0u;
    memset(trace, 0, sizeof(trace));
    erased = programming = false;
    fail_erase_passes = fail_program_passes = corrupt_passes = fail_end_passes = 0u;
    words_programmed = resets = 0u;
}

/* Runs commit; returns true if it ended in reset (it must never return). */
static bool run_commit(const launchcore_selfupdate_plan_t *plan)
{
    if (setjmp(reset_jump) == 0) {
        launchcore_selfupdate_commit(plan, &ops);
        assert(!"commit returned to its caller");
    }
    return resets == 1u;
}

static void test_prepare_rejects(void)
{
    launchcore_selfupdate_plan_t p = new_plan(1u);
    make_image(1000u);
    launchcore_selfupdate_request_t r = request(0u);
    assert(launchcore_selfupdate_prepare(&r, &p) == LAUNCHCORE_SELFUPDATE_ERR_SIZE);
    r = request(BOOT_SIZE + 32u);
    assert(launchcore_selfupdate_prepare(&r, &p) == LAUNCHCORE_SELFUPDATE_ERR_SIZE);
    r = request(1000u);
    r.source_addr = STAGE_BASE + STAGE_SIZE - 500u; /* runs past staging */
    assert(launchcore_selfupdate_prepare(&r, &p) == LAUNCHCORE_SELFUPDATE_ERR_SOURCE_RANGE);
    r = request(1000u);
    r.source_addr = BOOT_BASE; /* not from staging */
    assert(launchcore_selfupdate_prepare(&r, &p) == LAUNCHCORE_SELFUPDATE_ERR_SOURCE_RANGE);
    /* bad vector table: SP outside RAM, reset outside the bootloader */
    r = request(1000u);
    uint32_t bad = 0x20000000u;
    memcpy(&staged[0], &bad, 4);
    assert(launchcore_selfupdate_prepare(&r, &p) == LAUNCHCORE_SELFUPDATE_ERR_VECTOR);
    make_image(1000u);
    bad = 0x90040401u;
    memcpy(&staged[4], &bad, 4);
    assert(launchcore_selfupdate_prepare(&r, &p) == LAUNCHCORE_SELFUPDATE_ERR_VECTOR);
    make_image(1000u);
    r = request(4u);
    assert(launchcore_selfupdate_prepare(&r, &p) == LAUNCHCORE_SELFUPDATE_ERR_VECTOR);
    /* misconfigured plan */
    p.word_bytes = 6u;
    r = request(1000u);
    assert(launchcore_selfupdate_prepare(&r, &p) == LAUNCHCORE_SELFUPDATE_ERR_SIZE);
}

static void test_prepare_copies_and_pads(void)
{
    launchcore_selfupdate_plan_t p = new_plan(0u);
    make_image(1000u);
    memset(image, 0x00, sizeof(image));
    launchcore_selfupdate_request_t r = request(1000u);
    assert(launchcore_selfupdate_prepare(&r, &p) == LAUNCHCORE_SELFUPDATE_OK);
    assert(p.size == 1000u && p.attempts == 1u);
    assert(memcmp(image, staged, 1000u) == 0);
    const uint8_t *b = (const uint8_t *)image;
    for (uint32_t i = 1000u; i < BOOT_SIZE; ++i) assert(b[i] == 0xFFu);
}

static void test_commit_success(void)
{
    reset_fakes();
    launchcore_selfupdate_plan_t p = new_plan(1u);
    make_image(1000u);
    launchcore_selfupdate_request_t r = request(1000u);
    assert(launchcore_selfupdate_prepare(&r, &p) == LAUNCHCORE_SELFUPDATE_OK);
    assert(run_commit(&p));
    /* feed, begin, erase, program, lock, invalidate, verify, reset */
    assert(strcmp(trace, "WBEPLIR") == 0);
    assert(words_programmed == 32u); /* ceil(1000/32) flash words */
    assert(memcmp(target, staged, 1000u) == 0);
    for (uint32_t i = 1000u; i < 1024u; ++i) assert(target[i] == 0xFFu);
}

static void test_commit_failures_never_return(void)
{
    launchcore_selfupdate_plan_t p = new_plan(1u);
    make_image(1000u);
    launchcore_selfupdate_request_t r = request(1000u);
    assert(launchcore_selfupdate_prepare(&r, &p) == LAUNCHCORE_SELFUPDATE_OK);

    reset_fakes();
    fail_erase_passes = 1u;
    assert(run_commit(&p));
    assert(strcmp(trace, "WBER") == 0);

    reset_fakes();
    fail_program_passes = 1u;
    assert(run_commit(&p));
    assert(strcmp(trace, "WBEPLR") == 0); /* lock still issued after a failed word */
    assert(words_programmed == 2u);

    reset_fakes();
    fail_end_passes = 1u;
    assert(run_commit(&p));
    assert(strcmp(trace, "WBEPLR") == 0);

    reset_fakes();
    corrupt_passes = 1u; /* verify mismatch */
    assert(run_commit(&p));
    assert(strcmp(trace, "WBEPLIR") == 0);
    assert(memcmp(target, staged, 1000u) != 0);

    /* With retries, a transient failure is repaired before the reset. */
    p.attempts = 3u;
    reset_fakes();
    corrupt_passes = 1u;
    fail_erase_passes = 1u;
    assert(run_commit(&p));
    assert(strcmp(trace, "WBEWBEPLIWBEPLIR") == 0);
    assert(memcmp(target, staged, 1000u) == 0);
}

int main(void)
{
    test_prepare_rejects();
    test_prepare_copies_and_pads();
    test_commit_success();
    test_commit_failures_never_return();
    puts("selfupdate ok");
    return 0;
}
