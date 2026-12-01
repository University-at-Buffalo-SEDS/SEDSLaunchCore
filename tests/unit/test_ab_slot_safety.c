/*
 * A/B slot safety: images must be linked for the slot they occupy, and an
 * update must never target the slot the application is running from (or the
 * only fallback while a pending image is on trial).
 */
#include "launchcore/boot.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/recovery.h"
#include "launchcore/storage.h"
#include "launchcore/update.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define PAYLOAD_SIZE (LAUNCHCORE_VALIDATE_CHUNK_SIZE * 2u + 9u)
#define A LAUNCHCORE_SLOT_A
#define B LAUNCHCORE_SLOT_B
#define NONE LAUNCHCORE_SLOT_NONE

static uint8_t payload[PAYLOAD_SIZE];

static void make_image(launchcore_image_header_t *header, uint32_t linked_base, uint8_t seed)
{
    for (size_t i = 0; i < PAYLOAD_SIZE; ++i) payload[i] = (uint8_t)(i * 13u + seed);
    memset(header, 0, sizeof(*header));
    header->magic = LAUNCHCORE_IMAGE_MAGIC;
    header->header_version = LAUNCHCORE_IMAGE_HEADER_VERSION;
    header->header_size = sizeof(*header);
    header->image_size = PAYLOAD_SIZE;
    header->image_crc32 = launchcore_crc32(payload, PAYLOAD_SIZE);
    launchcore_sha256(payload, PAYLOAD_SIZE, header->image_sha256);
    header->version_major = seed;
    header->image_flags = LAUNCHCORE_IMAGE_FLAG_APPLICATION | LAUNCHCORE_IMAGE_FLAG_XIP;
    header->slot_base_addr = linked_base;
    header->vector_table_addr = linked_base + sizeof(*header);
    header->entry_addr = linked_base + sizeof(*header) + 1u;
    header->header_crc32 = launchcore_image_header_crc(header);
}

static void reset_metadata(const launchcore_metadata_t *md)
{
    const launchcore_storage_layout_t *layout = launchcore_storage_driver()->layout();
    assert(launchcore_storage_driver()->erase(layout->metadata0_base, layout->metadata_size) == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_storage_driver()->erase(layout->metadata1_base, layout->metadata_size) == LAUNCHCORE_STORAGE_OK);
    if (md != NULL) assert(launchcore_metadata_commit(md) == LAUNCHCORE_METADATA_OK);
}

static launchcore_metadata_t confirmed_a(void)
{
    launchcore_metadata_t md;
    launchcore_metadata_init_default(&md);
    md.active_slot = A;
    md.confirmed_slot = A;
    md.slot_a_state = LAUNCHCORE_SLOT_CONFIRMED;
    return md;
}

static launchcore_status_t stream_update(const launchcore_image_header_t *header)
{
    launchcore_update_info_t info;
    memset(&info, 0, sizeof(info));
    info.image_size = sizeof(*header) + PAYLOAD_SIZE;
    launchcore_status_t st = launchcore_update_begin(&info);
    if (st != LAUNCHCORE_OK) return st;
    assert(launchcore_update_write(header, sizeof(*header)) == LAUNCHCORE_OK);
    assert(launchcore_update_write(payload, PAYLOAD_SIZE) == LAUNCHCORE_OK);
    st = launchcore_update_finish();
    if (st != LAUNCHCORE_OK) assert(launchcore_update_abort() == LAUNCHCORE_OK);
    return st;
}

static void raw_install(launchcore_slot_id_t slot, const launchcore_image_header_t *header)
{
    uint32_t base = launchcore_slot_base(slot);
    assert(launchcore_storage_driver()->erase(base, 0x1000u) == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_storage_driver()->write(base, header, sizeof(*header)) == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_storage_driver()->write(base + sizeof(*header), payload, PAYLOAD_SIZE) == LAUNCHCORE_STORAGE_OK);
}

/* Issue: update_finish accepted an image whose header names the other slot. */
static void test_update_finish_rejects_wrong_slot_image(void)
{
    launchcore_metadata_t md = confirmed_a();
    reset_metadata(&md);
    launchcore_image_header_t header;
    make_image(&header, launchcore_slot_base(A), 2u); /* linked for A, lands in B */
    assert(stream_update(&header) == LAUNCHCORE_ERR_BAD_IMAGE);
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    assert(md.pending_slot == NONE);
    assert(md.confirmed_slot == A);
    assert(launchcore_metadata_slot_state(&md, B) == LAUNCHCORE_SLOT_BAD);

    make_image(&header, launchcore_slot_base(B), 2u);
    assert(stream_update(&header) == LAUNCHCORE_OK);
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    assert(md.pending_slot == B);
    assert(launchcore_metadata_slot_state(&md, B) == LAUNCHCORE_SLOT_PENDING);
}

/* Issue: the boot path never compared slot_base_addr with the slot. */
static void test_boot_check_rejects_wrong_slot_image(void)
{
    launchcore_image_header_t header;
    launchcore_image_header_t out;
    launchcore_metadata_t md = confirmed_a();

    make_image(&header, launchcore_slot_base(A), 3u);
    raw_install(B, &header);
    md.pending_slot = B;
    md.slot_b_state = LAUNCHCORE_SLOT_PENDING;
    memcpy(md.slot_b_hash, header.image_sha256, sizeof(md.slot_b_hash));
    assert(launchcore_boot_check_slot(&md, B, true, &out) == LAUNCHCORE_UPDATE_REASON_SLOT_MISMATCH);
    assert(launchcore_boot_check_slot(&md, B, false, &out) == LAUNCHCORE_UPDATE_REASON_SLOT_MISMATCH);

    raw_install(A, &header);
    memcpy(md.slot_a_hash, header.image_sha256, sizeof(md.slot_a_hash));
    assert(launchcore_boot_check_slot(&md, A, true, &out) == LAUNCHCORE_UPDATE_REASON_NONE);
    assert(out.vector_table_addr == launchcore_slot_base(A) + sizeof(out));

    make_image(&header, launchcore_slot_base(B), 3u);
    raw_install(B, &header);
    memcpy(md.slot_b_hash, header.image_sha256, sizeof(md.slot_b_hash));
    assert(launchcore_boot_check_slot(&md, B, true, &out) == LAUNCHCORE_UPDATE_REASON_NONE);

    /* Full validation still catches payload and metadata mismatches. */
    md.slot_b_hash[0] ^= 0x01u;
    assert(launchcore_boot_check_slot(&md, B, true, &out) == LAUNCHCORE_UPDATE_REASON_METADATA_HASH);
    /* The header's hash is compared with the record without a payload check
     * too: a slot never boots an image its metadata does not name (a valid
     * new image is adopted first, docs/boot_flow.md). */
    assert(launchcore_boot_check_slot(&md, B, false, &out) == LAUNCHCORE_UPDATE_REASON_METADATA_HASH);
    md.slot_b_hash[0] ^= 0x01u;
    assert(launchcore_boot_check_slot(&md, B, false, &out) == LAUNCHCORE_UPDATE_REASON_NONE);
}

/* Issue: right after a recovery install Slot A is pending and running, and
 * update_begin() picked Slot A as its target. */
static void test_update_after_recovery_install_targets_other_slot(void)
{
    reset_metadata(NULL);
    launchcore_image_header_t header;
    make_image(&header, launchcore_slot_base(A), 4u);
    assert(launchcore_recovery_install_begin(sizeof(header) + PAYLOAD_SIZE) == LAUNCHCORE_RECOVERY_OK);
    assert(launchcore_recovery_install_write(&header, sizeof(header)) == LAUNCHCORE_RECOVERY_OK);
    assert(launchcore_recovery_install_write(payload, PAYLOAD_SIZE) == LAUNCHCORE_RECOVERY_OK);
    assert(launchcore_recovery_install_finish() == LAUNCHCORE_RECOVERY_OK);

    launchcore_metadata_t md;
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    assert(md.pending_slot == A);
    assert(md.active_slot == NONE && md.confirmed_slot == NONE);
    assert(launchcore_metadata_running_slot(&md) == A);
    assert(launchcore_metadata_update_target(&md) == B);

    /* The bootloader counts the start of the pending image before the jump. */
    md.boot_attempts = 1u;
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);

    launchcore_update_info_t info;
    memset(&info, 0, sizeof(info));
    info.image_size = sizeof(header) + PAYLOAD_SIZE;
    assert(launchcore_update_begin(&info) == LAUNCHCORE_OK);
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    assert(md.update_slot == B);
    assert(md.pending_slot == A); /* the running trial image is untouched */
    assert(launchcore_metadata_slot_state(&md, A) == LAUNCHCORE_SLOT_PENDING);
    assert(launchcore_update_abort() == LAUNCHCORE_OK);

    /* Confirming that image confirms A, not whatever active_slot says. */
    assert(launchcore_confirm_boot() == LAUNCHCORE_OK);
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    assert(md.confirmed_slot == A && md.active_slot == A && md.pending_slot == NONE);
}

/* A second update cycle: active_slot still names the old image while the new
 * one runs on trial. confirm_boot must confirm the running image. */
static void test_confirm_boot_confirms_running_trial(void)
{
    launchcore_metadata_t md = confirmed_a();
    reset_metadata(&md);
    launchcore_image_header_t header;
    make_image(&header, launchcore_slot_base(B), 5u);
    assert(stream_update(&header) == LAUNCHCORE_OK);

    /* Not rebooted yet: the running image is A. Confirming it must neither
     * confirm nor cancel the queued B image. */
    assert(launchcore_confirm_boot() == LAUNCHCORE_OK);
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    assert(md.pending_slot == B && md.confirmed_slot == A);
    assert(launchcore_metadata_slot_state(&md, B) == LAUNCHCORE_SLOT_PENDING);

    /* Boot B on trial. */
    md.boot_attempts = 1u;
    md.update_result = LAUNCHCORE_UPDATE_RESULT_VALIDATED;
    assert(launchcore_metadata_commit(&md) == LAUNCHCORE_METADATA_OK);
    launchcore_update_info_t info;
    memset(&info, 0, sizeof(info));
    info.image_size = sizeof(header) + PAYLOAD_SIZE;
    /* Writing A now would destroy the only fallback of an unconfirmed image. */
    assert(launchcore_update_begin(&info) == LAUNCHCORE_ERR_BAD_STATE);

    assert(launchcore_confirm_boot() == LAUNCHCORE_OK);
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    assert(md.confirmed_slot == B && md.active_slot == B && md.pending_slot == NONE);
    assert(launchcore_metadata_slot_state(&md, B) == LAUNCHCORE_SLOT_CONFIRMED);
    assert(launchcore_metadata_slot_state(&md, A) == LAUNCHCORE_SLOT_VALID_ROLLBACK);
    assert(md.update_result == LAUNCHCORE_UPDATE_RESULT_SUCCESS);

    /* Next update goes to A, linked for A. */
    make_image(&header, launchcore_slot_base(B), 6u);
    assert(stream_update(&header) == LAUNCHCORE_ERR_BAD_IMAGE);
    make_image(&header, launchcore_slot_base(A), 6u);
    assert(stream_update(&header) == LAUNCHCORE_OK);
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK);
    assert(md.pending_slot == A);
}

typedef struct {
    const char *name;
    uint8_t pending, confirmed, active;
    uint8_t state_a, state_b;
    uint8_t attempts;
    uint32_t version_a, version_b;
    uint8_t running, target;
} slot_case_t;

#define E LAUNCHCORE_SLOT_EMPTY
#define W LAUNCHCORE_SLOT_WRITING
#define P LAUNCHCORE_SLOT_PENDING
#define C LAUNCHCORE_SLOT_CONFIRMED
#define R LAUNCHCORE_SLOT_VALID_ROLLBACK
#define X LAUNCHCORE_SLOT_BAD

static const slot_case_t cases[] = {
    /* name                                  pend  conf  act   A  B  att vA vB  running target */
    {"blank metadata",                       NONE, NONE, NONE, E, E, 0, 0, 0, NONE, A},
    {"interrupted first write",              NONE, NONE, NONE, W, E, 0, 0, 0, NONE, A},
    {"first write rejected",                 NONE, NONE, NONE, X, E, 0, 0, 0, NONE, A},
    {"confirmed A",                          NONE, A,    A,    C, E, 0, 0, 0, A,    B},
    {"confirmed B",                          NONE, B,    B,    R, C, 0, 0, 0, B,    A},
    {"confirmed A, B bad",                   NONE, A,    A,    C, X, 0, 0, 0, A,    B},
    {"confirmed A, B writing",               NONE, A,    A,    C, W, 0, 0, 0, A,    B},
    {"recovery install, not booted",         A,    NONE, NONE, P, E, 0, 0, 0, A,    B},
    {"recovery install, booted",             A,    NONE, NONE, P, E, 1, 0, 0, A,    B},
    {"recovery install over old B confirm",  A,    NONE, B,    P, R, 1, 0, 0, A,    B},
    {"queued B, not booted",                 B,    A,    A,    C, P, 0, 0, 0, A,    B},
    {"pending A, confirmed B rejected",      A,    B,    B,    P, X, 0, 0, 0, A,    B},
    {"queued A (B running), not booted",     A,    B,    B,    P, C, 0, 0, 0, B,    A},
    {"trial B, stale active A",              B,    A,    A,    C, P, 1, 0, 0, B,    NONE},
    {"trial B, last attempt",                B,    A,    A,    C, P, 3, 0, 0, B,    NONE},
    {"trial A, stale active B",              A,    B,    B,    P, C, 2, 0, 0, A,    NONE},
    {"trial B, confirmed A rejected",        B,    A,    A,    X, P, 1, 0, 0, B,    A},
    {"delta trial A",                        A,    A,    A,    P, R, 1, 0, 0, A,    B},
    {"rollbacks only, B newer",              NONE, NONE, NONE, R, R, 0, 1, 2, B,    A},
    {"rollbacks only, A newer",              NONE, NONE, NONE, R, R, 0, 3, 2, A,    B},
    {"rollback B only",                      NONE, NONE, NONE, X, R, 0, 0, 0, B,    A},
    {"pending slot not bootable",            B,    NONE, NONE, X, W, 0, 0, 0, NONE, NONE},
    {"pending B bad, confirmed A",           B,    A,    A,    C, X, 0, 0, 0, A,    B},
};

static void test_slot_state_table(void)
{
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const slot_case_t *c = &cases[i];
        launchcore_metadata_t md;
        launchcore_metadata_init_default(&md);
        md.pending_slot = c->pending;
        md.confirmed_slot = c->confirmed;
        md.active_slot = c->active;
        md.slot_a_state = c->state_a;
        md.slot_b_state = c->state_b;
        md.boot_attempts = c->attempts;
        md.slot_a_version = c->version_a;
        md.slot_b_version = c->version_b;
        launchcore_slot_id_t running = launchcore_metadata_running_slot(&md);
        launchcore_slot_id_t target = launchcore_metadata_update_target(&md);
        if (running != c->running || target != c->target) {
            fprintf(stderr, "%s: running=%u (want %u) target=%u (want %u)\n",
                c->name, running, c->running, target, c->target);
            assert(0);
        }
        /* Invariants: never the running slot; never the confirmed fallback
         * of an image on trial. */
        if (launchcore_slot_id_is_valid(target)) {
            assert(target != running);
            if (running == (launchcore_slot_id_t)c->pending && launchcore_slot_id_is_valid(running) &&
                c->confirmed != c->pending && launchcore_metadata_slot_bootable(&md, (launchcore_slot_id_t)c->confirmed)) {
                assert(target != (launchcore_slot_id_t)c->confirmed);
            }
        }
        /* Consistency with the bootloader: when the bootloader would start
         * a pending image now, that image is what runs afterwards. */
        launchcore_slot_id_t boot = launchcore_select_slot(&md);
        if (launchcore_slot_id_is_valid(boot) && boot == (launchcore_slot_id_t)c->pending &&
            md.boot_attempts > 0u) {
            assert(running == boot);
        }
    }
}

int main(void)
{
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
    test_slot_state_table();
    test_update_finish_rejects_wrong_slot_image();
    test_boot_check_rejects_wrong_slot_image();
    test_update_after_recovery_install_targets_other_slot();
    test_confirm_boot_confirms_running_trial();
    return 0;
}
