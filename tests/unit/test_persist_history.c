/* The strict writers' history check (strict_history in persist.c) against the
 * per-record form it replaced (persist_history_reference.c: the same journal
 * with LAUNCHCORE_PERSIST_HISTORY_KEYS 0, one get_strict per older record).
 * Every case runs one strict set, delete and reserve with both from the same
 * flash image and requires the same status, the same info (health, record,
 * generation, sequence), the same compaction flag and the same flash image
 * afterwards. Images: generated histories (valid, and with each history
 * violation get_strict reports: a dropped present key, an older or a
 * different record at the same sequence), more keys than the table (the
 * per-record fallback), and every image a power cut leaves in a strict write,
 * delete, reserve and boot repair, before and after repair. Then the read
 * bound: one write on a nearly full bank at the FC (8 KiB banks, 16-byte
 * writes) and Valve/Actuator (2 KiB, 8-byte) geometries stays under a fixed
 * number of flash reads; the per-record form read about 1.18 million times
 * (13.7 MB) on the FC bank. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "launchcore/persist.h"
#include "launchcore/storage.h"
#include "launchcore/image.h"
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

launchcore_persist_status_t ref_launchcore_persist_set_strict(uint32_t, const void *, size_t, launchcore_persist_strict_info_t *);
launchcore_persist_status_t ref_launchcore_persist_delete_strict(uint32_t, launchcore_persist_strict_info_t *);
launchcore_persist_status_t ref_launchcore_persist_reserve_strict(uint32_t, bool *, launchcore_persist_strict_info_t *);
launchcore_persist_status_t ref_launchcore_persist_repair_interrupted_strict(launchcore_persist_strict_info_t *, bool *);

#define STORE_MAX 0x4000u
static uint8_t flash[STORE_MAX], image[STORE_MAX], after_new[STORE_MAX];
static launchcore_storage_layout_t geometry;
static unsigned long reads, read_bytes, events, cut_at = UINT32_MAX;
static launchcore_storage_status_t f_init(void) { return LAUNCHCORE_STORAGE_OK; }
static launchcore_storage_status_t f_read(uint32_t a, void *p, uint32_t n) {
    assert(a + n <= geometry.persistent_data_size); ++reads; read_bytes += n; memcpy(p, flash + a, n);
    return LAUNCHCORE_STORAGE_OK;
}
static bool cut(void) { return events++ >= cut_at; }
static launchcore_storage_status_t f_write(uint32_t a, const void *p, uint32_t n) {
    const uint32_t w = geometry.persistent_data_write_size;
    assert(a % w == 0u && a + n <= geometry.persistent_data_size);
    for (uint32_t o = 0; o < n; o += w) {
        if (cut()) return LAUNCHCORE_STORAGE_ERR_WRITE;
        for (uint32_t i = o; i < n && i < o + w; ++i) {
            assert((flash[a + i] & ((const uint8_t *)p)[i]) == ((const uint8_t *)p)[i]);
            flash[a + i] = ((const uint8_t *)p)[i];
        }
    }
    return LAUNCHCORE_STORAGE_OK;
}
static launchcore_storage_status_t f_erase(uint32_t a, uint32_t n) {
    assert(a % geometry.persistent_data_erase_size == 0u && n % geometry.persistent_data_erase_size == 0u);
    for (uint32_t o = 0; o < n; o += geometry.persistent_data_write_size) {
        if (cut()) return LAUNCHCORE_STORAGE_ERR_ERASE;
        memset(flash + a + o, 0xFF, geometry.persistent_data_write_size);
    }
    return LAUNCHCORE_STORAGE_OK;
}
static const launchcore_storage_layout_t *f_layout(void) { return &geometry; }
static const launchcore_storage_driver_t driver = {.init = f_init, .read = f_read, .write = f_write, .erase = f_erase, .layout = f_layout};

static void use(uint32_t size, uint32_t erase, uint32_t write) {
    geometry = (launchcore_storage_layout_t){0};
    geometry.persistent_data_size = size; geometry.persistent_data_erase_size = erase;
    geometry.persistent_data_write_size = write;
    memset(flash, 0xFF, sizeof flash);
    launchcore_storage_set_driver(&driver);
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
}

static uint32_t rng = 0x2545F491u;
static uint32_t next(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

/* Raw image builder (persist.c's on-flash format). */
typedef struct __attribute__((packed)) { uint32_t magic; uint16_t version, size; uint32_t generation, crc, committed; } bank_header;
typedef struct __attribute__((packed)) { uint32_t magic, key, sequence; uint16_t value_size, flags; uint32_t value_crc, crc; } record_header;
static uint32_t align_w(uint32_t x) { const uint32_t w = geometry.persistent_data_write_size; return (x + w - 1u) & ~(w - 1u); }
static uint32_t records_at(void) { return align_w(align_w(16u) + 4u); }
static void put_bank(unsigned index, uint32_t generation) {
    const uint32_t base = index * (geometry.persistent_data_size / 2u);
    bank_header h = {0x4C435042u, 1u, (uint16_t)sizeof(bank_header), generation, 0u, 0x434F4D4Du};
    h.crc = launchcore_crc32(&h, offsetof(bank_header, crc));
    memcpy(flash + base, &h, 16u);
    memcpy(flash + base + align_w(16u), &h.committed, 4u);
}
static uint32_t put_record(unsigned index, uint32_t offset, uint32_t key, uint32_t sequence,
                           uint16_t flags, const uint8_t *value, uint16_t size) {
    const uint32_t base = index * (geometry.persistent_data_size / 2u);
    const uint32_t span = align_w(sizeof(record_header) + size);
    if (offset + span > geometry.persistent_data_size / 2u) return 0u;
    record_header r = {0x4C435052u, key, sequence, size, flags, launchcore_crc32(value, size), 0u};
    r.crc = launchcore_crc32(&r, offsetof(record_header, crc));
    memcpy(flash + base + offset, &r, sizeof r);
    memcpy(flash + base + offset + sizeof r, value, size);
    return offset + span;
}

typedef struct { launchcore_persist_status_t status; launchcore_persist_strict_info_t info; bool compacted; } outcome;
static unsigned long compared, differing_ops[3], statuses[8];

static outcome run(unsigned op, bool reference, uint32_t key, uint32_t min_free) {
    outcome o = {0};
    uint8_t value[3] = {(uint8_t)key, 0x5A, (uint8_t)min_free};
    if (op == 0u) o.status = reference ? ref_launchcore_persist_set_strict(key, value, 1u + key % 3u, &o.info)
                                       : launchcore_persist_set_strict(key, value, 1u + key % 3u, &o.info);
    else if (op == 1u) o.status = reference ? ref_launchcore_persist_delete_strict(key, &o.info)
                                            : launchcore_persist_delete_strict(key, &o.info);
    else o.status = reference ? ref_launchcore_persist_reserve_strict(min_free, &o.compacted, &o.info)
                              : launchcore_persist_reserve_strict(min_free, &o.compacted, &o.info);
    return o;
}

/* Both forms from the current flash image: same result, same flash after. */
static void compare(uint32_t key) {
    const uint32_t size = geometry.persistent_data_size;
    memcpy(image, flash, size);
    for (unsigned op = 0u; op < 3u; ++op) {
        const uint32_t min_free = op == 2u ? (next() % 2u ? size / 2u - records_at() - 64u : 64u) : 0u;
        memcpy(flash, image, size);
        const outcome fresh = run(op, false, key, min_free);
        memcpy(after_new, flash, size);
        memcpy(flash, image, size);
        const outcome reference = run(op, true, key, min_free);
        if (fresh.status != reference.status || memcmp(&fresh.info, &reference.info, sizeof fresh.info) != 0 ||
            fresh.compacted != reference.compacted || memcmp(after_new, flash, size) != 0) {
            fprintf(stderr, "op %u key %u: new status %d health %d record %d gen %u seq %u compacted %d; "
                    "reference status %d health %d record %d gen %u seq %u compacted %d; flash %s\n",
                    op, (unsigned)key, fresh.status, fresh.info.health, fresh.info.record,
                    (unsigned)fresh.info.bank_generation, (unsigned)fresh.info.max_sequence, fresh.compacted,
                    reference.status, reference.info.health, reference.info.record,
                    (unsigned)reference.info.bank_generation, (unsigned)reference.info.max_sequence,
                    reference.compacted, memcmp(after_new, flash, size) ? "differs" : "same");
            ++differing_ops[op];
        }
        ++compared; ++statuses[fresh.status & 7u];
    }
    memcpy(flash, image, size);
}

/* A two-bank history: an older bank of random records, then a newer bank that
 * carries each older key on (or, as a violation, drops it, lowers its
 * sequence, or changes it at the same sequence) and appends new records. */
static unsigned ambiguous_built;
static void generated(unsigned keys, unsigned violations) {
    memset(flash, 0xFF, geometry.persistent_data_size);
    const uint32_t generation = 1u + next() % 5u;
    put_bank(0, generation);
    put_bank(1, generation + 1u);
    struct { uint32_t sequence; uint16_t flags; uint8_t value[3]; uint16_t size; bool seen; } latest[48] = {0};
    uint32_t offset = records_at(), sequence = 0u;
    const unsigned older_records = 1u + next() % 24u;
    for (unsigned i = 0; i < older_records; ++i) {
        const uint32_t key = 1u + next() % keys;
        sequence += 1u + next() % 3u;
        uint8_t value[3] = {(uint8_t)next(), (uint8_t)next(), (uint8_t)next()};
        const uint16_t size = (uint16_t)(next() % 4u), flags = (uint16_t)(next() % 5u == 0u);
        const uint32_t end = put_record(0, offset, key, sequence, flags, value, flags ? 0u : size);
        if (end == 0u) break;
        offset = end;
        latest[key].sequence = sequence; latest[key].flags = flags; latest[key].seen = true;
        latest[key].size = flags ? 0u : size; memcpy(latest[key].value, value, 3);
    }
    /* Newer bank: the latest of each key in key order (as a compaction copies
     * them, in sequence order here), then new writes. */
    offset = records_at();
    uint32_t order[48]; unsigned n = 0;
    for (uint32_t key = 1; key <= keys; ++key) if (latest[key].seen) order[n++] = key;
    for (unsigned i = 1; i < n; ++i)
        for (unsigned j = i; j > 0 && latest[order[j]].sequence < latest[order[j - 1]].sequence; --j) {
            const uint32_t t = order[j]; order[j] = order[j - 1]; order[j - 1] = t;
        }
    uint32_t newer = 0u;
    bool violated = false;
    for (unsigned i = 0; i < n; ++i) {
        const uint32_t key = order[i];
        unsigned action = violations ? next() % 6u : 0u;
        uint8_t value[3]; memcpy(value, latest[key].value, 3);
        uint32_t seq = latest[key].sequence; uint16_t flags = latest[key].flags, size = latest[key].size;
        if (action == 1u) { violated = true; continue; }                          /* dropped */
        if (action == 2u && seq > 1u) { violated = true; seq -= 1u; }              /* older sequence */
        if (action == 3u && size != 0u) { violated = true; value[0] ^= 1u; }       /* same sequence, other value */
        if (action == 4u) { violated = true; flags ^= 1u; size = flags ? 0u : size; } /* other flags */
        if (seq <= newer) seq = newer + 1u;                                        /* keep the bank in order */
        const uint32_t end = put_record(1, offset, key, seq, flags, value, size);
        if (end == 0u) break;
        offset = end; newer = seq;
    }
    const unsigned appended = next() % 6u;
    for (unsigned i = 0; i < appended; ++i) {
        uint8_t value[3] = {(uint8_t)next(), 0, 0};
        const uint32_t end = put_record(1, offset, 1u + next() % (keys + 2u), ++newer + (next() % 2u), 0u, value, 1u);
        if (end == 0u) break;
        offset = end; newer = newer + 1u;
    }
    if (violated) ++ambiguous_built;
}

static void generated_images(void) {
    static const uint32_t geometries[][3] = {{0x400u, 0x200u, 8u}, {0x400u, 0x200u, 16u}, {0x1000u, 0x800u, 8u}};
    static const unsigned key_counts[] = {1u, 3u, 8u, 23u, 24u, 25u, 40u};
    for (unsigned g = 0; g < 3; ++g)
        for (unsigned k = 0; k < sizeof key_counts / sizeof key_counts[0]; ++k)
            for (unsigned round = 0; round < 60u; ++round) {
                use(geometries[g][0], geometries[g][1], geometries[g][2]);
                generated(key_counts[k], round % 3u);
                compare(1u + next() % (key_counts[k] + 1u));
            }
}

/* Real stores through two compactions with many keys (table and fallback). */
static void written_images(void) {
    static const unsigned key_counts[] = {2u, 8u, 24u, 25u, 45u};
    for (unsigned k = 0; k < 5u; ++k) {
        use(0x1000u, 0x800u, 8u);
        launchcore_persist_strict_info_t info; uint8_t v[2] = {0};
        assert(launchcore_persist_provision_virgin_strict(1000u, v, 2, &info) == LAUNCHCORE_PERSIST_OK);
        for (unsigned i = 0; i < 160u; ++i) {
            const uint32_t key = 1u + i % key_counts[k];
            v[0] = (uint8_t)i;
            const launchcore_persist_status_t s = i % 11u == 5u ? launchcore_persist_delete_strict(key, &info)
                                                               : launchcore_persist_set_strict(key, v, 1u + i % 2u, &info);
            if (s == LAUNCHCORE_PERSIST_NO_SPACE) break;
            assert(s == LAUNCHCORE_PERSIST_OK);
            if (i % 7u == 0u) compare(key);
        }
    }
}

/* Every image a power cut leaves in each strict operation and in the repair. */
static void power_cut_images(void) {
    static const uint32_t geometries[][3] = {{0x400u, 0x200u, 8u}, {0x400u, 0x200u, 16u}};
    unsigned cuts = 0;
    for (unsigned g = 0; g < 2u; ++g)
        for (unsigned op = 0; op < 3u; ++op) {
            for (unsigned at = 0;; ++at) {
                use(geometries[g][0], geometries[g][1], geometries[g][2]);
                launchcore_persist_strict_info_t info; uint8_t v[2] = {7, 7};
                assert(launchcore_persist_provision_virgin_strict(1000u, v, 2, &info) == LAUNCHCORE_PERSIST_OK);
                /* Both banks in use and the active one too full for the next
                 * record, so each operation compacts. */
                launchcore_persist_space_t space;
                for (unsigned i = 0;; ++i) {
                    v[0] = (uint8_t)i;
                    assert(launchcore_persist_set_strict(1u + i % 4u, v, 1u, &info) == LAUNCHCORE_PERSIST_OK);
                    assert(launchcore_persist_space_strict(&space, &info) == LAUNCHCORE_PERSIST_OK);
                    if (info.bank_generation >= 3u &&
                        space.free < LAUNCHCORE_PERSIST_RECORD_SPAN(0u, geometry.persistent_data_write_size)) break;
                }
                events = 0; cut_at = at;
                bool compacted;
                launchcore_persist_status_t s = op == 0u ? launchcore_persist_set_strict(2u, v, 2u, &info)
                    : op == 1u ? launchcore_persist_delete_strict(3u, &info)
                    : launchcore_persist_reserve_strict(geometry.persistent_data_size / 2u - 96u, &compacted, &info);
                cut_at = UINT32_MAX;
                const bool finished = s != LAUNCHCORE_PERSIST_STORAGE_ERROR;
                compare(2u);                              /* the cut image */
                bool changed;
                memcpy(image, flash, geometry.persistent_data_size);
                launchcore_persist_status_t r = launchcore_persist_repair_interrupted_strict(&info, &changed);
                uint8_t repaired[STORE_MAX]; memcpy(repaired, flash, geometry.persistent_data_size);
                launchcore_persist_strict_info_t ref_info; bool ref_changed;
                memcpy(flash, image, geometry.persistent_data_size);
                assert(ref_launchcore_persist_repair_interrupted_strict(&ref_info, &ref_changed) == r);
                assert(ref_changed == changed && memcmp(repaired, flash, geometry.persistent_data_size) == 0);
                compare(3u);                              /* the repaired image */
                ++cuts;
                if (finished) break;
            }
        }
    printf("power cuts: %u images, each compared cut and repaired\n", cuts);
}

/* One write on a nearly full bank whose predecessor holds about as many
 * records: reads and bytes, and host time. */
static void read_bound(uint32_t size, uint32_t erase, uint32_t write, unsigned long max_reads, const char *name) {
    use(size, erase, write);
    launchcore_persist_strict_info_t info; uint8_t v[16] = {0};
    assert(launchcore_persist_provision_virgin_strict(1u, v, 8u, &info) == LAUNCHCORE_PERSIST_OK);
    uint32_t first = 0u; launchcore_persist_space_t space;
    for (unsigned i = 0;; ++i) {
        v[0] = (uint8_t)i;
        assert(launchcore_persist_set_strict(2u + i % 8u, v, 1u, &info) == LAUNCHCORE_PERSIST_OK);
        assert(launchcore_persist_space_strict(&space, &info) == LAUNCHCORE_PERSIST_OK);
        if (first == 0u) first = info.bank_generation;
        if (info.bank_generation >= first + 2u && space.free < 3u * LAUNCHCORE_PERSIST_RECORD_SPAN(1u, write)) break;
    }
    memcpy(image, flash, size);
    reads = read_bytes = 0;
    v[0] = 0xAA;
    assert(launchcore_persist_set_strict(2u, v, 1u, &info) == LAUNCHCORE_PERSIST_OK);
    const unsigned long new_reads = reads, new_bytes = read_bytes;
    memcpy(flash, image, size); reads = read_bytes = 0;
    assert(ref_launchcore_persist_set_strict(2u, v, 1u, &info) == LAUNCHCORE_PERSIST_OK);
    const unsigned long ref_reads = reads, ref_bytes = read_bytes;
    double seconds[2];
    for (unsigned form = 0; form < 2u; ++form) {
        struct timespec a, b; unsigned runs = 0;
        timespec_get(&a, TIME_UTC);
        do {
            memcpy(flash, image, size);
            assert((form ? ref_launchcore_persist_set_strict : launchcore_persist_set_strict)(2u, v, 1u, &info) ==
                   LAUNCHCORE_PERSIST_OK);
            ++runs; timespec_get(&b, TIME_UTC);
        } while ((double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) * 1e-9 < 0.2);
        seconds[form] = ((double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) * 1e-9) / runs;
    }
    printf("%s (%u B banks, %u B writes, %u records/bank): one write %lu reads, %lu B, %.3f ms host "
           "(per-record history: %lu reads, %lu B, %.3f ms)\n", name, (unsigned)(size / 2u), (unsigned)write,
           (unsigned)(space.used / LAUNCHCORE_PERSIST_RECORD_SPAN(1u, write)), new_reads, new_bytes,
           seconds[0] * 1e3, ref_reads, ref_bytes, seconds[1] * 1e3);
    assert(new_reads <= max_reads);
}

int main(void) {
    generated_images();
    written_images();
    power_cut_images();
    printf("compared %lu operations (%u generated images with history violations); status counts: "
           "ok %lu, not found %lu, invalid %lu, no space %lu, storage %lu, corrupt %lu\n",
           compared, ambiguous_built, statuses[0], statuses[1], statuses[2], statuses[3], statuses[4], statuses[5]);
    assert(differing_ops[0] == 0u && differing_ops[1] == 0u && differing_ops[2] == 0u);
    assert(statuses[LAUNCHCORE_PERSIST_CORRUPT] != 0u && statuses[LAUNCHCORE_PERSIST_OK] != 0u);
    read_bound(0x4000u, 0x2000u, 16u, 20000u, "FC");
    read_bound(0x1000u, 0x800u, 8u, 6000u, "Valve/Actuator");
    return 0;
}
