/*
 * Routing storage driver: one launchcore_storage_driver_t over several backend
 * drivers, selected by address range, with optional per-route geometry checks
 * and lazy slot erase. See launchcore/storage_route.h and docs/storage.md.
 *
 * Lazy erase keeps two RAM bits per sector: "pending" (an erase was requested
 * in this session and is still owed) and "erased" (erased in this session).
 * Neither survives a reset, so after a power loss no sector counts as erased
 * until the next erase request re-arms it; an interrupted update simply erases
 * again on its next attempt.
 */
#include "launchcore/storage_route.h"
#include <stddef.h>
#include <string.h>

#define LAZY_WORDS ((LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS + 31u) / 32u)
#define BLANK_CHUNK 64u

static const launchcore_storage_route_table_t *route_table;
static uint32_t lazy_pending[LAZY_WORDS];
static uint32_t lazy_erased[LAZY_WORDS];
static const launchcore_storage_layout_t empty_layout;

static bool bit_get(const uint32_t *map, uint32_t i) { return (map[i / 32u] & (1u << (i % 32u))) != 0u; }
static void bit_set(uint32_t *map, uint32_t i) { map[i / 32u] |= 1u << (i % 32u); }
static void bit_clear(uint32_t *map, uint32_t i) { map[i / 32u] &= ~(1u << (i % 32u)); }

static uint32_t unit_of(const launchcore_storage_route_t *r)
{
    return r->geometry.program_unit > 1u ? r->geometry.program_unit : 1u;
}

static bool is_lazy(const launchcore_storage_route_t *r)
{
    return (r->flags & LAUNCHCORE_STORAGE_ROUTE_LAZY_ERASE) != 0u;
}

static bool span_within(uint64_t base, uint64_t size, uint32_t addr, uint32_t len)
{
    return addr >= base && (uint64_t)addr + len <= base + size;
}

/* The route owning [addr, addr + len), or NULL when the range is in no route
 * or straddles a route boundary. A zero-length request needs addr in a route. */
static const launchcore_storage_route_t *find_route(uint32_t addr, uint32_t len, uint32_t *index)
{
    if (route_table == NULL) return NULL;
    for (uint32_t i = 0; i < route_table->route_count; ++i) {
        const launchcore_storage_route_t *r = &route_table->routes[i];
        if (addr < r->base || (uint64_t)addr >= (uint64_t)r->base + r->size) continue;
        if (!span_within(r->base, r->size, addr, len)) return NULL;
        if (index != NULL) *index = i;
        return r;
    }
    return NULL;
}

static bool writable(const launchcore_storage_route_t *r, uint32_t addr, uint32_t len)
{
    if (r->writable_count == 0u) return true;
    for (uint32_t i = 0; i < r->writable_count; ++i) {
        if (span_within(r->writable[i].base, r->writable[i].size, addr, len)) return true;
    }
    return false;
}

/* Index of the route's first sector in the shared lazy bitmaps. */
static uint32_t lazy_first_sector(uint32_t index)
{
    uint32_t first = 0u;
    for (uint32_t i = 0; i < index; ++i) {
        const launchcore_storage_route_t *r = &route_table->routes[i];
        if (is_lazy(r)) first += r->size / r->geometry.erase_size;
    }
    return first;
}

static void unit_map_clear(const launchcore_storage_route_t *r, uint32_t offset, uint32_t len)
{
    if (r->unit_map == NULL) return;
    uint32_t unit = unit_of(r);
    uint64_t first = ((uint64_t)offset + unit - 1u) / unit;
    uint64_t end = ((uint64_t)offset + len) / unit;
    for (uint64_t u = first; u < end; ++u) bit_clear(r->unit_map, (uint32_t)u);
}

/* Erases sector `sector` of a lazy route whose first bitmap index is `first`. */
static launchcore_storage_status_t lazy_erase_sector(const launchcore_storage_route_t *r, uint32_t first,
    uint32_t sector)
{
    uint32_t es = r->geometry.erase_size;
    launchcore_storage_status_t st = r->driver->erase(r->base + sector * es, es);
    if (st != LAUNCHCORE_STORAGE_OK) return st;
    bit_clear(lazy_pending, first + sector);
    bit_set(lazy_erased, first + sector);
    unit_map_clear(r, sector * es, es);
    return LAUNCHCORE_STORAGE_OK;
}

/* Checks that the unit-aligned route range [offset, end) holds no unit
 * programmed since its last erase: unit_map bits clear and every byte 0xFF. */
static launchcore_storage_status_t check_unprogrammed(const launchcore_storage_route_t *r, uint32_t offset,
    uint32_t end)
{
    if (r->unit_map != NULL) {
        uint32_t unit = unit_of(r);
        for (uint32_t u = offset / unit; u < end / unit; ++u) {
            if (bit_get(r->unit_map, u)) return LAUNCHCORE_STORAGE_ERR_WRITE;
        }
    }
    uint8_t buffer[BLANK_CHUNK];
    while (offset < end) {
        uint32_t take = end - offset > BLANK_CHUNK ? BLANK_CHUNK : end - offset;
        launchcore_storage_status_t st = r->driver->read(r->base + offset, buffer, take);
        if (st != LAUNCHCORE_STORAGE_OK) return st;
        for (uint32_t i = 0; i < take; ++i) {
            if (buffer[i] != 0xFFu) return LAUNCHCORE_STORAGE_ERR_WRITE;
        }
        offset += take;
    }
    return LAUNCHCORE_STORAGE_OK;
}

static bool route_valid(const launchcore_storage_route_t *r)
{
    const launchcore_storage_driver_t *d = r->driver;
    if (r->size == 0u || (uint64_t)r->base + r->size > 0x100000000ull) return false;
    if (d == NULL || d->init == NULL || d->erase == NULL || d->write == NULL || d->read == NULL) return false;
    uint32_t unit = unit_of(r);
    uint32_t es = r->geometry.erase_size;
    if (r->size % unit != 0u) return false;
    if (es != 0u && (r->size % es != 0u || es % unit != 0u)) return false;
    if (is_lazy(r) && es == 0u) return false;
    if (r->writable_count != 0u && r->writable == NULL) return false;
    for (uint32_t i = 0; i < r->writable_count; ++i) {
        if (r->writable[i].size == 0u ||
            !span_within(r->base, r->size, r->writable[i].base, r->writable[i].size)) return false;
    }
    return true;
}

launchcore_storage_status_t launchcore_storage_route_configure(const launchcore_storage_route_table_t *table)
{
    route_table = NULL;
    memset(lazy_pending, 0, sizeof(lazy_pending));
    memset(lazy_erased, 0, sizeof(lazy_erased));
    if (table == NULL || table->layout == NULL || table->routes == NULL || table->route_count == 0u) {
        return LAUNCHCORE_STORAGE_ERR_INIT;
    }
    uint64_t lazy_sectors = 0u;
    for (uint32_t i = 0; i < table->route_count; ++i) {
        const launchcore_storage_route_t *r = &table->routes[i];
        if (!route_valid(r)) return LAUNCHCORE_STORAGE_ERR_INIT;
        if (is_lazy(r)) lazy_sectors += r->size / r->geometry.erase_size;
        for (uint32_t j = 0; j < i; ++j) {
            const launchcore_storage_route_t *o = &table->routes[j];
            if ((uint64_t)r->base < (uint64_t)o->base + o->size &&
                (uint64_t)o->base < (uint64_t)r->base + r->size) return LAUNCHCORE_STORAGE_ERR_INIT;
        }
    }
    if (lazy_sectors > LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS) return LAUNCHCORE_STORAGE_ERR_INIT;
    for (uint32_t i = 0; i < table->route_count; ++i) {
        const launchcore_storage_route_t *r = &table->routes[i];
        if (r->unit_map != NULL) {
            memset(r->unit_map, 0, LAUNCHCORE_STORAGE_ROUTE_UNIT_MAP_WORDS(r->size, unit_of(r)) * sizeof(uint32_t));
        }
    }
    route_table = table;
    return LAUNCHCORE_STORAGE_OK;
}

static bool driver_seen(uint32_t index, uint32_t flags)
{
    const launchcore_storage_driver_t *d = route_table->routes[index].driver;
    for (uint32_t j = 0; j < index; ++j) {
        const launchcore_storage_route_t *o = &route_table->routes[j];
        if (o->driver == d && (o->flags & flags) == flags) return true;
    }
    return false;
}

static launchcore_storage_status_t route_init(void)
{
    if (route_table == NULL) return LAUNCHCORE_STORAGE_ERR_INIT;
    /* Lazy state is deliberately kept: the core calls init() again at every
     * update begin, and erases owed in this session must stay owed. */
    for (uint32_t i = 0; i < route_table->route_count; ++i) {
        if (driver_seen(i, 0u)) continue;
        launchcore_storage_status_t st = route_table->routes[i].driver->init();
        if (st != LAUNCHCORE_STORAGE_OK) return st;
    }
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t route_erase(uint32_t addr, uint32_t len)
{
    if (route_table == NULL) return LAUNCHCORE_STORAGE_ERR_INIT;
    uint32_t index;
    const launchcore_storage_route_t *r = find_route(addr, len, &index);
    if (r == NULL) return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (len == 0u) return r->driver->erase(addr, len);
    if (!writable(r, addr, len)) return LAUNCHCORE_STORAGE_ERR_RANGE;
    uint32_t offset = addr - r->base;
    uint32_t es = r->geometry.erase_size;
    if (es != 0u && (offset % es != 0u || len % es != 0u)) return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (!is_lazy(r)) {
        launchcore_storage_status_t st = r->driver->erase(addr, len);
        if (st == LAUNCHCORE_STORAGE_OK) unit_map_clear(r, offset, len);
        return st;
    }
    uint32_t first = lazy_first_sector(index);
    uint32_t sector = offset / es;
    for (uint32_t s = sector; s < sector + len / es; ++s) {
        bit_set(lazy_pending, first + s);
        bit_clear(lazy_erased, first + s);
    }
    /* The head sector is erased now: an interrupted update never leaves a
     * stale image header behind, and the header write that follows is quick. */
    return lazy_erase_sector(r, first, sector);
}

static launchcore_storage_status_t route_write(uint32_t addr, const void *data, uint32_t len)
{
    if (route_table == NULL) return LAUNCHCORE_STORAGE_ERR_INIT;
    if (data == NULL) return LAUNCHCORE_STORAGE_ERR_RANGE;
    uint32_t index;
    const launchcore_storage_route_t *r = find_route(addr, len, &index);
    if (r == NULL) return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (len == 0u) return r->driver->write(addr, data, len);
    if (!writable(r, addr, len)) return LAUNCHCORE_STORAGE_ERR_RANGE;
    uint32_t unit = unit_of(r);
    uint32_t offset = addr - r->base;
    if (offset % unit != 0u) return LAUNCHCORE_STORAGE_ERR_RANGE;
    if ((r->flags & LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT) == 0u && len % unit != 0u) {
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    }
    /* The route size is a multiple of the unit, so the padded end fits. */
    uint32_t end = offset + len;
    uint32_t unit_end = (uint32_t)((((uint64_t)end + unit - 1u) / unit) * unit);
    bool lazy = is_lazy(r);
    uint32_t es = r->geometry.erase_size;
    uint32_t first = lazy ? lazy_first_sector(index) : 0u;

    if (lazy) {
        for (uint32_t s = offset / es; s <= (end - 1u) / es; ++s) {
            if (!bit_get(lazy_pending, first + s) && !bit_get(lazy_erased, first + s)) {
                return LAUNCHCORE_STORAGE_ERR_WRITE;
            }
        }
    }
    if (lazy || (r->flags & LAUNCHCORE_STORAGE_ROUTE_NO_REPROGRAM) != 0u) {
        /* Sectors still owed an erase are blank once erased; check the rest. */
        uint32_t pos = offset;
        while (pos < unit_end) {
            uint32_t piece_end = unit_end;
            if (lazy && (uint64_t)(pos / es + 1u) * es < piece_end) piece_end = (pos / es + 1u) * es;
            if (!(lazy && bit_get(lazy_pending, first + pos / es))) {
                launchcore_storage_status_t st = check_unprogrammed(r, pos, piece_end);
                if (st != LAUNCHCORE_STORAGE_OK) return st;
            }
            pos = piece_end;
        }
    }
    if (lazy) {
        for (uint32_t s = offset / es; s <= (end - 1u) / es; ++s) {
            if (!bit_get(lazy_pending, first + s)) continue;
            launchcore_storage_status_t st = lazy_erase_sector(r, first, s);
            if (st != LAUNCHCORE_STORAGE_OK) return st;
        }
    }
    launchcore_storage_status_t st = r->driver->write(addr, data, len);
    /* Even a failed program may have touched every unit in the range. */
    if (r->unit_map != NULL) {
        for (uint32_t u = offset / unit; u < unit_end / unit; ++u) bit_set(r->unit_map, u);
    }
    return st;
}

static launchcore_storage_status_t route_read(uint32_t addr, void *data, uint32_t len)
{
    if (route_table == NULL) return LAUNCHCORE_STORAGE_ERR_INIT;
    if (data == NULL) return LAUNCHCORE_STORAGE_ERR_RANGE;
    const launchcore_storage_route_t *r = find_route(addr, len, NULL);
    if (r == NULL) return LAUNCHCORE_STORAGE_ERR_RANGE;
    return r->driver->read(addr, data, len);
}

static launchcore_storage_status_t route_enable_memory_mapped(void)
{
    if (route_table == NULL) return LAUNCHCORE_STORAGE_ERR_INIT;
    for (uint32_t i = 0; i < route_table->route_count; ++i) {
        const launchcore_storage_route_t *r = &route_table->routes[i];
        if ((r->flags & LAUNCHCORE_STORAGE_ROUTE_MEMORY_MAPPED) == 0u ||
            driver_seen(i, LAUNCHCORE_STORAGE_ROUTE_MEMORY_MAPPED)) continue;
        if (r->driver->enable_memory_mapped == NULL) return LAUNCHCORE_STORAGE_ERR_INIT;
        launchcore_storage_status_t st = r->driver->enable_memory_mapped();
        if (st != LAUNCHCORE_STORAGE_OK) return st;
    }
    return LAUNCHCORE_STORAGE_OK;
}

static bool route_is_executable_addr(uint32_t addr)
{
    const launchcore_storage_route_t *r = find_route(addr, 0u, NULL);
    return r != NULL && r->driver->is_executable_addr != NULL && r->driver->is_executable_addr(addr);
}

static const launchcore_storage_layout_t *route_layout(void)
{
    return route_table != NULL ? route_table->layout : &empty_layout;
}

const launchcore_storage_driver_t launchcore_storage_route_driver = {
    .init = route_init,
    .erase = route_erase,
    .write = route_write,
    .read = route_read,
    .enable_memory_mapped = route_enable_memory_mapped,
    .is_executable_addr = route_is_executable_addr,
    .layout = route_layout,
};
