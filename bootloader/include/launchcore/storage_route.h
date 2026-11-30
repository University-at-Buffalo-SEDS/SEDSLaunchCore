#pragma once

/*
 * Routing storage driver (bootloader/src/storage_route.c, opt-in).
 *
 * Composes several backend launchcore_storage_driver_t instances into the one
 * driver LaunchCore uses, by address range, and optionally enforces flash
 * geometry rules and lazy (erase-on-first-write) slot erase per route.
 * Boards that do not compile storage_route.c pay nothing. docs/storage.md
 * describes the rules; in short:
 *
 *   - Every request must lie entirely inside one route. A request that falls
 *     in no route, or straddles two routes, fails with
 *     LAUNCHCORE_STORAGE_ERR_RANGE; requests are never split.
 *   - Backends receive absolute addresses, unchanged.
 *   - Several routes may share one backend (e.g. a lazy route for the slots and
 *     an eager route for metadata on the same external chip).
 *
 * There is one routing driver per program: configure it once at start-up and
 * register it:
 *
 *     launchcore_storage_route_configure(&board_routes);
 *     launchcore_storage_set_driver(&launchcore_storage_route_driver);
 */

#include "launchcore/config.h"
#include "launchcore/storage.h"
#include <stdbool.h>
#include <stdint.h>

/* Erases of this route only arm its sectors: each sector is erased right
 * before its first write in this session, and a write into a sector that was
 * not erased in this session is refused (LAUNCHCORE_STORAGE_ERR_WRITE). The
 * first sector of every erase is still erased immediately, so a stale image
 * header never survives an erase. Requires geometry.erase_size. */
#define LAUNCHCORE_STORAGE_ROUTE_LAZY_ERASE (1u << 0)
/* A program unit may be programmed only once per erase: writes must land on
 * units that read fully erased (0xFF) and, when unit_map is given, have not
 * been programmed in this session. Refusals return LAUNCHCORE_STORAGE_ERR_WRITE.
 * Lazy routes always apply this check to sectors erased earlier. */
#define LAUNCHCORE_STORAGE_ROUTE_NO_REPROGRAM (1u << 1)
/* A write may end inside a program unit; the backend pads the rest of that
 * unit with 0xFF and the whole unit counts as programmed. Without this flag
 * write lengths must be a multiple of geometry.program_unit. */
#define LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT (1u << 2)
/* enable_memory_mapped() is forwarded to this route's backend. */
#define LAUNCHCORE_STORAGE_ROUTE_MEMORY_MAPPED (1u << 3)

typedef struct {
    uint32_t base;
    uint32_t size;
} launchcore_storage_window_t;

typedef struct {
    /* Erase sector size. Non-zero: erases must be sector aligned relative to
     * the route base and a whole number of sectors. Zero: unchecked. */
    uint32_t erase_size;
    /* Program unit (flash word / ECC unit). Writes must start on a unit
     * boundary relative to the route base. 0 or 1: byte programmable. */
    uint32_t program_unit;
} launchcore_storage_geometry_t;

typedef struct {
    uint32_t base;
    uint32_t size; /* base + size may equal 2^32 */
    const launchcore_storage_driver_t *driver;
    launchcore_storage_geometry_t geometry;
    uint32_t flags; /* LAUNCHCORE_STORAGE_ROUTE_* */
    /* Optional write protection: when writable_count != 0, every erase and
     * write must lie inside one of these windows (LAUNCHCORE_STORAGE_ERR_RANGE
     * otherwise). Reads are not restricted. */
    const launchcore_storage_window_t *writable;
    uint32_t writable_count;
    /* Optional RAM bitmap, one bit per program unit of the route
     * (size / program_unit bits, zero-initialised), recording units programmed
     * since their last erase in this session. Makes NO_REPROGRAM exact for
     * data that is itself 0xFF. NULL: rely on the blank read check only. */
    uint32_t *unit_map;
} launchcore_storage_route_t;

/* Words for a route's unit_map: uint32_t map[LAUNCHCORE_STORAGE_ROUTE_UNIT_MAP_WORDS(size, unit)]. */
#define LAUNCHCORE_STORAGE_ROUTE_UNIT_MAP_WORDS(size, unit) ((((size) / (unit)) + 31u) / 32u)

typedef struct {
    const launchcore_storage_layout_t *layout;
    const launchcore_storage_route_t *routes;
    uint32_t route_count;
} launchcore_storage_route_table_t;

/* Validates and selects the route table and clears all lazy-erase state (a
 * reset: no sector counts as erased). Routes must not overlap; lazy routes
 * together may hold at most LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS sectors.
 * Returns LAUNCHCORE_STORAGE_ERR_INIT and leaves the driver unconfigured
 * (every call failing with LAUNCHCORE_STORAGE_ERR_INIT) when the table is
 * invalid. The table must stay valid while it is in use. */
launchcore_storage_status_t launchcore_storage_route_configure(const launchcore_storage_route_table_t *table);

extern const launchcore_storage_driver_t launchcore_storage_route_driver;
