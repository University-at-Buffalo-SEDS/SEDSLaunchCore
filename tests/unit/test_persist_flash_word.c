/* Persistent store on flash that programs whole write units once.
 *
 * The mock enforces STM32H7 internal-flash rules for every write size: a
 * write starts on a write-unit boundary, partial units are padded with 0xFF,
 * and a unit may be programmed only when it is fully erased and has not been
 * programmed since its sector was erased. Erases are whole sectors. Every unit
 * program and sector erase is one power-cut point.
 *
 * Write size 32 (H7 flash word) runs the legacy and strict APIs, compaction,
 * and a cut at every program/erase step followed by repair. Write sizes 4, 8
 * and 16 run the same sweeps and must reproduce, byte for byte, the flash
 * images of the layout boards already ship (golden CRCs recorded from the
 * persist.c that predates the 32-byte layout). */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "launchcore/image.h"
#include "launchcore/persist.h"
#include "launchcore/storage.h"
#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define SECTOR 512u
#define BANK (2u * SECTOR)
#define REGION (2u * BANK)
#define REGION_BASE UINT32_C(0x00010000)
#define MAX_UNIT 32u

static uint8_t flash[REGION];
static uint8_t programmed[REGION / 4u];
static launchcore_storage_layout_t geometry;
static uint32_t unit;
static unsigned long events, cut_at;
static bool cut_fired;
static unsigned violations, partial_writes;

static bool in_region(uint32_t a, uint32_t n)
{
    return a >= REGION_BASE && a - REGION_BASE <= REGION && n <= REGION - (a - REGION_BASE);
}

static bool power_cut(void)
{
    if (cut_fired) return true;
    if (events++ >= cut_at) cut_fired = true;
    return cut_fired;
}

static launchcore_storage_status_t flash_init(void) { return LAUNCHCORE_STORAGE_OK; }

static launchcore_storage_status_t flash_read(uint32_t a, void *p, uint32_t n)
{
    if (p == NULL || !in_region(a, n)) { ++violations; return LAUNCHCORE_STORAGE_ERR_RANGE; }
    memcpy(p, flash + (a - REGION_BASE), n);
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t flash_write(uint32_t a, const void *p, uint32_t n)
{
    if (p == NULL || n == 0u || !in_region(a, n) || a % unit != 0u) {
        ++violations;
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    }
    if (n % unit != 0u) ++partial_writes;
    const uint8_t *src = p;
    const uint32_t offset = a - REGION_BASE;
    for (uint32_t o = 0u; o < n; o += unit) {
        uint8_t word[MAX_UNIT];
        const uint32_t take = n - o < unit ? n - o : unit;
        memset(word, 0xFF, unit);
        memcpy(word, src + o, take);
        const uint32_t at = offset + o;
        bool erased = programmed[at / unit] == 0u;
        for (uint32_t i = 0u; i < unit; ++i) erased = erased && flash[at + i] == 0xFFu;
        if (!erased) { ++violations; return LAUNCHCORE_STORAGE_ERR_WRITE; }
        if (power_cut()) return LAUNCHCORE_STORAGE_ERR_WRITE;
        memcpy(flash + at, word, unit);
        programmed[at / unit] = 1u;
    }
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t flash_erase(uint32_t a, uint32_t n)
{
    if (n == 0u || !in_region(a, n) || (a - REGION_BASE) % SECTOR != 0u || n % SECTOR != 0u) {
        ++violations;
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    }
    for (uint32_t o = 0u; o < n; o += SECTOR) {
        if (power_cut()) return LAUNCHCORE_STORAGE_ERR_ERASE;
        const uint32_t at = a - REGION_BASE + o;
        memset(flash + at, 0xFF, SECTOR);
        for (uint32_t i = 0u; i < SECTOR; i += unit) programmed[(at + i) / unit] = 0u;
    }
    return LAUNCHCORE_STORAGE_OK;
}

static const launchcore_storage_layout_t *flash_layout(void) { return &geometry; }

static const launchcore_storage_driver_t h7_flash = {
    .init = flash_init, .erase = flash_erase, .write = flash_write, .read = flash_read, .layout = flash_layout,
};

static void power_on(void)
{
    cut_at = ULONG_MAX;
    cut_fired = false;
}

static void reset(uint32_t write_size)
{
    unit = write_size;
    memset(flash, 0xFF, sizeof flash);
    memset(programmed, 0, sizeof programmed);
    geometry = (launchcore_storage_layout_t){
        .persistent_data_base = REGION_BASE,
        .persistent_data_size = REGION,
        .persistent_data_erase_size = SECTOR,
        .persistent_data_write_size = write_size,
    };
    launchcore_storage_set_driver(&h7_flash);
    events = 0u;
    violations = partial_writes = 0u;
    power_on();
}

/* ------------------------------------------------------------- scripts */

#define NKEYS 4u
static const uint32_t keys[NKEYS] = {
    UINT32_C(0x4B455930), UINT32_C(0x4B455931), UINT32_C(0x4B455932), UINT32_C(0x4B455933),
};

typedef enum { OP_L_INIT, OP_L_SET, OP_L_DEL, OP_S_PROVISION, OP_S_SET, OP_S_DEL } op_kind_t;
typedef struct { op_kind_t kind; uint8_t key; uint16_t len; uint8_t seed; } op_t;
typedef struct { bool present; uint16_t len; uint8_t seed; } entry_t;

#define MAX_OPS 80u
static op_t legacy_ops[MAX_OPS], strict_ops[MAX_OPS];
static unsigned legacy_count, strict_count;

static void fill(uint8_t *v, uint16_t len, uint8_t seed)
{
    for (uint16_t i = 0u; i < len; ++i) v[i] = (uint8_t)(seed * 31u + i * 7u + 1u);
}

static unsigned build(op_t *ops, bool strict)
{
    unsigned n = 0u;
    const op_kind_t set = strict ? OP_S_SET : OP_L_SET, del = strict ? OP_S_DEL : OP_L_DEL;
    if (strict) ops[n++] = (op_t){OP_S_PROVISION, 0u, 8u, 1u};
    else {
        ops[n++] = (op_t){OP_L_INIT, 0u, 0u, 0u};
        ops[n++] = (op_t){set, 0u, 8u, 1u};
    }
    ops[n++] = (op_t){set, 1u, 40u, 2u};
    ops[n++] = (op_t){set, 2u, LAUNCHCORE_PERSIST_MAX_VALUE_SIZE, 3u};
    ops[n++] = (op_t){del, 1u, 0u, 0u};
    /* Enough appends to compact at least once at every write size and twice
     * at 32 bytes. */
    for (unsigned i = 0u; i < 45u; ++i) ops[n++] = (op_t){set, 0u, 8u, (uint8_t)(10u + i)};
    ops[n++] = (op_t){set, 1u, 12u, 99u};
    ops[n++] = (op_t){del, 2u, 0u, 0u};
    ops[n++] = (op_t){set, 3u, 0u, 0u};
    assert(n <= MAX_OPS);
    return n;
}

static launchcore_persist_status_t execute(const op_t *op)
{
    uint8_t value[LAUNCHCORE_PERSIST_MAX_VALUE_SIZE];
    launchcore_persist_strict_info_t info;
    fill(value, op->len, op->seed);
    switch (op->kind) {
    case OP_L_INIT: return launchcore_persist_init();
    case OP_L_SET: return launchcore_persist_set(keys[op->key], value, op->len);
    case OP_L_DEL: return launchcore_persist_delete(keys[op->key]);
    case OP_S_PROVISION: return launchcore_persist_provision_virgin_strict(keys[op->key], value, op->len, &info);
    case OP_S_SET: return launchcore_persist_set_strict(keys[op->key], value, op->len, &info);
    case OP_S_DEL: return launchcore_persist_delete_strict(keys[op->key], &info);
    }
    return LAUNCHCORE_PERSIST_INVALID_ARGUMENT;
}

static entry_t applied(const op_t *op)
{
    return op->kind == OP_L_DEL || op->kind == OP_S_DEL ? (entry_t){false, 0u, 0u} :
        (entry_t){true, op->len, op->seed};
}

typedef struct {
    entry_t model[NKEYS];
    int uncertain;     /* key whose interrupted write may or may not have landed */
    entry_t pending;   /* that write's value */
    bool provisioned;  /* a strict store has been committed at least once */
    uint32_t fold;     /* CRC of every image and status along the way */
} run_t;

static void fold(run_t *run, const void *data, uint32_t size)
{
    const uint32_t parts[2] = {run->fold, launchcore_crc32(data, size)};
    run->fold = launchcore_crc32(parts, sizeof parts);
}

static void no_violations(void)
{
    assert(violations == 0u);
    if (unit > 16u) assert(partial_writes == 0u);
}

/* Runs ops until the power cut; returns how many ran to completion. */
static unsigned run_until_cut(const op_t *ops, unsigned count, run_t *run)
{
    for (unsigned i = 0u; i < count; ++i) {
        const bool provisioning = ops[i].kind == OP_S_PROVISION || ops[i].kind == OP_L_INIT;
        launchcore_persist_status_t status = execute(&ops[i]);
        fold(run, &status, sizeof status);
        no_violations();
        if (status == LAUNCHCORE_PERSIST_OK) {
            if (ops[i].kind != OP_L_INIT) run->model[ops[i].key] = applied(&ops[i]);
            if (provisioning) run->provisioned = true;
            if (!cut_fired) continue;
            return i + 1u;
        }
        assert(cut_fired);
        if (ops[i].kind != OP_L_INIT) {
            run->uncertain = ops[i].key;
            run->pending = applied(&ops[i]);
        }
        return i;
    }
    return count;
}

typedef enum { READ_LEGACY, READ_STRICT } reader_t;

static bool matches(const entry_t *expected, launchcore_persist_status_t status, const uint8_t *value, size_t size)
{
    if (!expected->present) return status == LAUNCHCORE_PERSIST_NOT_FOUND;
    uint8_t want[LAUNCHCORE_PERSIST_MAX_VALUE_SIZE];
    fill(want, expected->len, expected->seed);
    return status == LAUNCHCORE_PERSIST_OK && size == expected->len && memcmp(value, want, size) == 0;
}

/* Every committed value reads back; the interrupted one reads old or new and
 * is then fixed in the model. */
static void verify(run_t *run, reader_t reader)
{
    for (unsigned k = 0u; k < NKEYS; ++k) {
        uint8_t value[LAUNCHCORE_PERSIST_MAX_VALUE_SIZE];
        size_t size = sizeof value;
        launchcore_persist_strict_info_t info;
        launchcore_persist_status_t status = reader == READ_LEGACY ?
            launchcore_persist_get(keys[k], value, &size) :
            launchcore_persist_get_strict(keys[k], value, &size, &info);
        if ((int)k == run->uncertain) {
            if (matches(&run->pending, status, value, size)) run->model[k] = run->pending;
            else assert(matches(&run->model[k], status, value, size));
        } else {
            assert(matches(&run->model[k], status, value, size));
        }
    }
    run->uncertain = -1;
    no_violations();
}

static void fold_image(run_t *run)
{
    fold(run, flash, sizeof flash);
}

/* Power-cycle recovery for either script, then one more write proves the
 * store accepts writes without reprogramming any unit. */
static void recover(run_t *run, bool strict)
{
    launchcore_persist_strict_info_t info;
    bool repaired = false;
    if (!strict && unit > 16u) {
        /* A record header fits in one 32-byte unit, so a cut never tears it:
         * legacy readers recover without the strict repair. */
        assert(launchcore_persist_init() == LAUNCHCORE_PERSIST_OK);
        run_t copy = *run;
        verify(&copy, READ_LEGACY);
        fold_image(run);
    }
    assert(launchcore_persist_repair_interrupted_strict(&info, &repaired) == LAUNCHCORE_PERSIST_OK);
    fold(run, &repaired, sizeof repaired);
    assert(info.health == LAUNCHCORE_PERSIST_HEALTH_HEALTHY || info.health == LAUNCHCORE_PERSIST_HEALTH_VIRGIN);
    if (info.health == LAUNCHCORE_PERSIST_HEALTH_VIRGIN) {
        for (unsigned k = 0u; k < NKEYS; ++k) {
            if ((int)k != run->uncertain) assert(!run->model[k].present);
        }
        assert(strict ? !run->provisioned : true);
    }
    repaired = true;
    assert(launchcore_persist_repair_interrupted_strict(&info, &repaired) == LAUNCHCORE_PERSIST_OK && !repaired);
    fold_image(run);
    const bool virgin = info.health == LAUNCHCORE_PERSIST_HEALTH_VIRGIN;
    if (virgin) {
        run->uncertain = -1;
    } else {
        run_t legacy_view = *run;
        verify(run, READ_STRICT);
        verify(&legacy_view, READ_LEGACY);
        assert(memcmp(legacy_view.model, run->model, sizeof run->model) == 0);
    }
    if (!strict) assert(launchcore_persist_init() == LAUNCHCORE_PERSIST_OK);

    const op_t extra = {strict ? (virgin ? OP_S_PROVISION : OP_S_SET) : OP_L_SET, 3u, 20u, 77u};
    assert(execute(&extra) == LAUNCHCORE_PERSIST_OK);
    run->model[3] = applied(&extra);
    verify(run, strict ? READ_STRICT : READ_LEGACY);
    assert(launchcore_persist_probe_strict(&info) == LAUNCHCORE_PERSIST_OK &&
        info.health == LAUNCHCORE_PERSIST_HEALTH_HEALTHY);
    verify(run, READ_STRICT);
    verify(run, READ_LEGACY);
    fold_image(run);
}

static uint32_t sweep(uint32_t write_size, bool strict, unsigned long *cuts)
{
    const op_t *ops = strict ? strict_ops : legacy_ops;
    const unsigned count = strict ? strict_count : legacy_count;
    run_t full = {.uncertain = -1};
    reset(write_size);
    assert(run_until_cut(ops, count, &full) == count);
    const unsigned long total = events;
    launchcore_persist_strict_info_t info;
    assert(launchcore_persist_probe_strict(&info) == LAUNCHCORE_PERSIST_OK &&
        info.health == LAUNCHCORE_PERSIST_HEALTH_HEALTHY && info.bank_generation >= (write_size > 16u ? 3u : 2u));
    verify(&full, READ_STRICT);
    verify(&full, READ_LEGACY);
    run_t all = {.uncertain = -1};
    fold_image(&all);
    for (unsigned long p = 0u; p < total; ++p) {
        run_t run = {.uncertain = -1, .fold = all.fold};
        reset(write_size);
        cut_at = p;
        (void)run_until_cut(ops, count, &run);
        assert(cut_fired);
        fold_image(&run);
        power_on();
        recover(&run, strict);
        all.fold = run.fold;
    }
    *cuts = total;
    return all.fold;
}

/* ------------------------------------------------- 32-byte flash words */

static uint32_t word_at(uint32_t offset)
{
    uint32_t w;
    memcpy(&w, flash + offset, sizeof w);
    return w;
}

static bool erased_range(uint32_t offset, uint32_t size)
{
    for (uint32_t i = 0u; i < size; ++i) if (flash[offset + i] != 0xFFu) return false;
    return true;
}

static void flash_word_layout(void)
{
    reset(32u);
    uint8_t value[8];
    fill(value, sizeof value, 5u);
    launchcore_persist_strict_info_t info;
    assert(launchcore_persist_provision_virgin_strict(keys[0], value, sizeof value, &info) == LAUNCHCORE_PERSIST_OK);
    no_violations();
    /* Header fields in word 0, commit word alone in word 1, records from word 2. */
    assert(word_at(0u) == UINT32_C(0x4C435042));
    assert(launchcore_crc32(flash, 12u) == word_at(12u));
    assert(erased_range(16u, 16u));
    assert(word_at(32u) == UINT32_C(0x434F4D4D));
    assert(erased_range(36u, 28u));
    assert(word_at(64u) == UINT32_C(0x4C435052));
    assert(erased_range(96u, BANK - 96u));
    assert(erased_range(BANK, BANK));

    /* Legacy format writes the same layout, and both APIs read each other. */
    reset(32u);
    assert(launchcore_persist_init() == LAUNCHCORE_PERSIST_OK);
    assert(word_at(32u) == UINT32_C(0x434F4D4D) && erased_range(16u, 16u) && erased_range(36u, BANK - 36u));
    assert(launchcore_persist_probe_strict(&info) == LAUNCHCORE_PERSIST_OK &&
        info.health == LAUNCHCORE_PERSIST_HEALTH_HEALTHY);
    assert(launchcore_persist_set(keys[1], value, sizeof value) == LAUNCHCORE_PERSIST_OK);
    assert(word_at(64u) == UINT32_C(0x4C435052));
    uint8_t got[8];
    size_t size = sizeof got;
    assert(launchcore_persist_get_strict(keys[1], got, &size, &info) == LAUNCHCORE_PERSIST_OK &&
        size == sizeof got && memcmp(got, value, sizeof got) == 0);
    assert(launchcore_persist_set_strict(keys[2], value, 3u, &info) == LAUNCHCORE_PERSIST_OK);
    size = sizeof got;
    assert(launchcore_persist_get(keys[2], got, &size) == LAUNCHCORE_PERSIST_OK && size == 3u);
    assert(launchcore_persist_delete(keys[1]) == LAUNCHCORE_PERSIST_OK);
    size = sizeof got;
    assert(launchcore_persist_get_strict(keys[1], got, &size, &info) == LAUNCHCORE_PERSIST_NOT_FOUND &&
        info.record == LAUNCHCORE_PERSIST_RECORD_DELETED);
    no_violations();

    /* Damaged gap words are corruption, not data. */
    uint32_t zero = 0u;
    memcpy(flash + 20u, &zero, sizeof zero);
    assert(launchcore_persist_probe_strict(&info) == LAUNCHCORE_PERSIST_CORRUPT);
    memset(flash + 20u, 0xFF, 4u);
    memcpy(flash + 40u, &zero, sizeof zero);
    assert(launchcore_persist_probe_strict(&info) == LAUNCHCORE_PERSIST_CORRUPT);
    printf("flash word 32: header word, commit word, records from word 2, legacy/strict agree: PASS\n");
}

/* Golden sweep CRCs at write sizes 4, 8, 16 from the pre-change persist.c. */
static const uint32_t golden_legacy[3] = {UINT32_C(0x65e82d36), UINT32_C(0x966875e6), UINT32_C(0x5e65a0d3)};
static const uint32_t golden_strict[3] = {UINT32_C(0xafb2fb89), UINT32_C(0x4d74fa79), UINT32_C(0x20bd4b1c)};

int main(void)
{
    legacy_count = build(legacy_ops, false);
    strict_count = build(strict_ops, true);
    flash_word_layout();
    static const uint32_t sizes[4] = {4u, 8u, 16u, 32u};
    int mismatches = 0;
    for (unsigned s = 0u; s < 4u; ++s) {
        for (unsigned strict = 0u; strict < 2u; ++strict) {
            unsigned long cuts;
            const uint32_t crc = sweep(sizes[s], strict != 0u, &cuts);
            printf("write size %2u %s: %lu power cuts recovered, image fold %08lx", (unsigned)sizes[s],
                strict ? "strict" : "legacy", cuts, (unsigned long)crc);
            bool pass = true;
            if (sizes[s] <= 16u) {
                const uint32_t want = (strict ? golden_strict : golden_legacy)[s];
                printf(" (golden %08lx)", (unsigned long)want);
                pass = crc == want;
                if (!pass) ++mismatches;
            }
            printf(": %s\n", pass ? "PASS" : "FAIL");
        }
    }
    assert(mismatches == 0);
    return 0;
}
