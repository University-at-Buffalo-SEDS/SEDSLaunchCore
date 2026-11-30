/* Routing storage driver: routing, holes, straddling, delegation, geometry. */
#include "launchcore/storage_route.h"
#include "route_mock_backend.h"
#include <assert.h>
#include <string.h>

/* Two backends with a hole between them, and a third adjacent to the second. */
MOCK_BACKEND(lo, 0x1000u, 0x4000u, 0x1000u, 1u)
MOCK_BACKEND(hi, 0x8000u, 0x4000u, 0x1000u, 16u)
MOCK_BACKEND(adj, 0xC000u, 0x1000u, 0x100u, 1u)

static const launchcore_storage_layout_t layout = {
    .slot_a_base = 0x8000u,
    .slot_a_size = 0x2000u,
    .slot_b_base = 0xA000u,
    .slot_b_size = 0x2000u,
    .metadata0_base = 0x1000u,
    .metadata1_base = 0x2000u,
    .metadata_size = 0x1000u,
};

static const launchcore_storage_window_t lo_windows[] = {{0x1000u, 0x2000u}, {0x4000u, 0x1000u}};
static uint32_t hi_units[LAUNCHCORE_STORAGE_ROUTE_UNIT_MAP_WORDS(0x4000u, 16u)];

static launchcore_storage_route_t routes[] = {
    {.base = 0x1000u, .size = 0x4000u, .driver = &lo_backend, .geometry = {0x1000u, 1u},
        .writable = lo_windows, .writable_count = 2u},
    {.base = 0x8000u, .size = 0x4000u, .driver = &hi_backend, .geometry = {0x1000u, 16u},
        .flags = LAUNCHCORE_STORAGE_ROUTE_NO_REPROGRAM | LAUNCHCORE_STORAGE_ROUTE_MEMORY_MAPPED,
        .unit_map = hi_units},
    {.base = 0xC000u, .size = 0x1000u, .driver = &adj_backend},
};
static const launchcore_storage_route_table_t table = {&layout, routes, 3u};

static const launchcore_storage_driver_t *const d = &launchcore_storage_route_driver;

static void reset_all(void)
{
    lo_reset_counters();
    hi_reset_counters();
    adj_reset_counters();
}

static void test_unconfigured(void)
{
    uint8_t b = 0;
    assert(launchcore_storage_route_configure(NULL) == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(d->init() == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(d->read(0x1000u, &b, 1u) == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(d->write(0x1000u, &b, 1u) == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(d->erase(0x1000u, 0x1000u) == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(d->enable_memory_mapped() == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(!d->is_executable_addr(0x8000u));
    assert(d->layout() != NULL && d->layout()->slot_a_size == 0u);
}

static void test_invalid_tables(void)
{
    launchcore_storage_route_t bad[2];
    launchcore_storage_route_table_t t = {&layout, bad, 2u};
    /* Overlap. */
    memcpy(bad, routes, sizeof(bad));
    bad[1].base = 0x4000u;
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(d->init() == LAUNCHCORE_STORAGE_ERR_INIT);
    /* Size not a multiple of the erase sector or program unit. */
    memcpy(bad, routes, sizeof(bad));
    bad[0].size = 0x4800u;
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_ERR_INIT);
    memcpy(bad, routes, sizeof(bad));
    bad[1].geometry.erase_size = 0x1008u;
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_ERR_INIT);
    /* Missing driver, empty route, window outside the route, wrap past 4 GiB. */
    memcpy(bad, routes, sizeof(bad));
    bad[0].driver = NULL;
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_ERR_INIT);
    memcpy(bad, routes, sizeof(bad));
    bad[0].size = 0u;
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_ERR_INIT);
    static const launchcore_storage_window_t outside = {0x7000u, 0x2000u};
    memcpy(bad, routes, sizeof(bad));
    bad[1].writable = &outside;
    bad[1].writable_count = 1u;
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_ERR_INIT);
    memcpy(bad, routes, sizeof(bad));
    bad[1].base = 0xFFFFF000u;
    bad[1].size = 0x2000u;
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_ERR_INIT);
    /* Lazy erase needs an erase size. */
    memcpy(bad, routes, sizeof(bad));
    bad[1].geometry.erase_size = 0u;
    bad[1].flags |= LAUNCHCORE_STORAGE_ROUTE_LAZY_ERASE;
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_ERR_INIT);
    /* A route may end exactly at 4 GiB. */
    memcpy(bad, routes, sizeof(bad));
    bad[1].base = 0xFFFFC000u;
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_OK);
    uint8_t b;
    assert(d->read(0xFFFFFFFFu, &b, 1u) == LAUNCHCORE_STORAGE_ERR_RANGE); /* hi backend refuses: not its window */
    assert(d->read(0xFFFFFFFFu, &b, 2u) == LAUNCHCORE_STORAGE_ERR_RANGE);
}

static void test_init(void)
{
    assert(launchcore_storage_route_configure(&table) == LAUNCHCORE_STORAGE_OK);
    assert(d->layout() == &layout);
    reset_all();
    assert(d->init() == LAUNCHCORE_STORAGE_OK);
    assert(lo_init_calls == 1u && hi_init_calls == 1u && adj_init_calls == 1u);
    /* The first failure is returned and later backends are not initialised. */
    hi_init_result = LAUNCHCORE_STORAGE_ERR_READ;
    reset_all();
    assert(d->init() == LAUNCHCORE_STORAGE_ERR_READ);
    assert(lo_init_calls == 1u && hi_init_calls == 1u && adj_init_calls == 0u);
    hi_init_result = LAUNCHCORE_STORAGE_OK;

    /* A backend shared by two routes is initialised once. */
    launchcore_storage_route_t shared[2] = {routes[0], routes[0]};
    shared[0].size = 0x2000u;
    shared[0].writable_count = 0u;
    shared[1].base = 0x3000u;
    shared[1].size = 0x2000u;
    shared[1].writable_count = 0u;
    launchcore_storage_route_table_t t = {&layout, shared, 2u};
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_OK);
    reset_all();
    assert(d->init() == LAUNCHCORE_STORAGE_OK);
    assert(lo_init_calls == 1u);
}

static void test_routing(void)
{
    assert(launchcore_storage_route_configure(&table) == LAUNCHCORE_STORAGE_OK);
    assert(d->init() == LAUNCHCORE_STORAGE_OK);
    uint8_t buf[32];
    reset_all();
    /* Boundaries inside each route are fine. */
    assert(d->read(0x1000u, buf, 1u) == LAUNCHCORE_STORAGE_OK);
    assert(d->read(0x4FFFu, buf, 1u) == LAUNCHCORE_STORAGE_OK);
    assert(d->read(0x4FE0u, buf, 32u) == LAUNCHCORE_STORAGE_OK);
    assert(lo_read_calls == 3u && hi_read_calls == 0u);
    assert(d->read(0x8000u, buf, 32u) == LAUNCHCORE_STORAGE_OK && hi_read_calls == 1u);
    /* Holes and edges outside every route. */
    assert(d->read(0x0FFFu, buf, 1u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->read(0x5000u, buf, 1u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->read(0x7FFFu, buf, 1u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->read(0xD000u, buf, 1u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(0x6000u, 0x1000u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(0x6000u, buf, 1u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    /* Straddling into a hole or into the adjacent route is refused, not split. */
    assert(d->read(0x4FF0u, buf, 32u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->read(0x7FF0u, buf, 32u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->read(0xBFF0u, buf, 32u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(0xB000u, 0x2000u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    memset(buf, 0x5A, sizeof(buf));
    assert(d->write(0xBFF0u, buf, 32u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->read(0xFFFFFFF0u, buf, 32u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(lo_read_calls == 3u && hi_read_calls == 1u && adj_read_calls == 0u);
    assert(hi_erase_calls == 0u && adj_erase_calls == 0u && hi_write_calls == 0u && adj_write_calls == 0u);
    /* NULL buffers. */
    assert(d->read(0x1000u, NULL, 1u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(0x1000u, NULL, 1u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    /* Addresses reach the backend unchanged. */
    assert(d->erase(0xC000u, 0x100u) == LAUNCHCORE_STORAGE_OK && adj_sector_erases[0] == 1u);
    assert(d->write(0xC0FFu, buf, 1u) == LAUNCHCORE_STORAGE_OK);
    uint8_t back = 0;
    assert(d->read(0xC0FFu, &back, 1u) == LAUNCHCORE_STORAGE_OK && back == 0x5Au);
}

static void test_delegation(void)
{
    assert(launchcore_storage_route_configure(&table) == LAUNCHCORE_STORAGE_OK);
    reset_all();
    assert(d->enable_memory_mapped() == LAUNCHCORE_STORAGE_OK);
    assert(hi_mmap_calls == 1u && lo_mmap_calls == 0u && adj_mmap_calls == 0u);
    hi_mmap_result = LAUNCHCORE_STORAGE_ERR_INIT;
    assert(d->enable_memory_mapped() == LAUNCHCORE_STORAGE_ERR_INIT);
    hi_mmap_result = LAUNCHCORE_STORAGE_OK;
    assert(d->is_executable_addr(0x8000u));
    assert(d->is_executable_addr(0xC000u));
    assert(!d->is_executable_addr(0x6000u));
    assert(!d->is_executable_addr(0xD000u));
}

static void test_write_protect(void)
{
    assert(launchcore_storage_route_configure(&table) == LAUNCHCORE_STORAGE_OK);
    uint8_t buf[16] = {1};
    reset_all();
    assert(d->erase(0x1000u, 0x2000u) == LAUNCHCORE_STORAGE_OK);
    assert(d->erase(0x4000u, 0x1000u) == LAUNCHCORE_STORAGE_OK);
    assert(d->erase(0x3000u, 0x1000u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    /* Spanning two windows is not inside one window. */
    assert(d->erase(0x2000u, 0x3000u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(0x3000u, buf, 1u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(0x2FFFu, buf, 2u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(0x2FFFu, buf, 1u) == LAUNCHCORE_STORAGE_OK);
    /* Reads are never restricted. */
    assert(d->read(0x3000u, buf, 16u) == LAUNCHCORE_STORAGE_OK);
    assert(lo_erase_calls == 2u && lo_write_calls == 1u);
}

static void test_geometry(void)
{
    assert(launchcore_storage_route_configure(&table) == LAUNCHCORE_STORAGE_OK);
    uint8_t buf[64];
    memset(buf, 0x11, sizeof(buf));
    reset_all();
    /* Erase alignment relative to the route base. */
    assert(d->erase(0x8800u, 0x1000u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(0x8000u, 0x800u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->erase(0x8000u, 0x4000u) == LAUNCHCORE_STORAGE_OK);
    /* Program unit: aligned start, whole units without PARTIAL_UNIT. */
    assert(d->write(0x8008u, buf, 16u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(0x8000u, buf, 17u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(0x8000u, buf, 32u) == LAUNCHCORE_STORAGE_OK);
    assert(hi_write_calls == 1u);
    /* No re-program: a unit written since the erase is refused... */
    assert(d->write(0x8010u, buf, 16u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    assert(d->write(0x8000u, buf, 64u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    /* ...even if its content reads erased (unit_map), */
    uint8_t ff[16];
    memset(ff, 0xFF, sizeof(ff));
    assert(d->write(0x8100u, ff, 16u) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x8100u, buf, 16u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    /* ...and data left by an earlier session (blank check, unit_map reset). */
    assert(launchcore_storage_route_configure(&table) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x8000u, buf, 16u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    assert(d->write(0x8020u, buf, 16u) == LAUNCHCORE_STORAGE_OK);
    assert(hi_write_calls == 3u && hi_dirty_writes == 0u);
    /* Erasing makes the units programmable again. */
    assert(d->erase(0x8000u, 0x1000u) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x8000u, buf, 16u) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x8100u, buf, 16u) == LAUNCHCORE_STORAGE_OK);
    assert(hi_dirty_writes == 0u);
    /* A route without NO_REPROGRAM passes overwrites to the backend. */
    assert(d->write(0xC000u, buf, 1u) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0xC000u, buf, 1u) == LAUNCHCORE_STORAGE_OK);
    assert(adj_dirty_writes == 1u);
}

static void test_partial_unit(void)
{
    launchcore_storage_route_t r[1] = {routes[1]};
    r[0].flags |= LAUNCHCORE_STORAGE_ROUTE_PARTIAL_UNIT;
    launchcore_storage_route_table_t t = {&layout, r, 1u};
    assert(launchcore_storage_route_configure(&t) == LAUNCHCORE_STORAGE_OK);
    uint8_t buf[40];
    memset(buf, 0x22, sizeof(buf));
    assert(d->erase(0x9000u, 0x1000u) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x9000u, buf, 20u) == LAUNCHCORE_STORAGE_OK);
    /* The padded tail of the last unit counts as programmed. */
    assert(d->write(0x9010u, buf, 16u) == LAUNCHCORE_STORAGE_ERR_WRITE);
    assert(d->write(0x9014u, buf, 4u) == LAUNCHCORE_STORAGE_ERR_RANGE);
    assert(d->write(0x9020u, buf, 1u) == LAUNCHCORE_STORAGE_OK);
    uint8_t back[32];
    assert(d->read(0x9000u, back, 32u) == LAUNCHCORE_STORAGE_OK);
    assert(memcmp(back, buf, 20u) == 0 && back[20] == 0xFFu && back[31] == 0xFFu);
}

static void test_zero_length(void)
{
    assert(launchcore_storage_route_configure(&table) == LAUNCHCORE_STORAGE_OK);
    uint8_t b = 0;
    reset_all();
    /* Zero-length requests go to the owning backend, which decides. */
    assert(d->read(0x8000u, &b, 0u) == LAUNCHCORE_STORAGE_OK);
    assert(d->write(0x8000u, &b, 0u) == LAUNCHCORE_STORAGE_ERR_RANGE && hi_write_calls == 1u);
    assert(d->read(0x6000u, &b, 0u) == LAUNCHCORE_STORAGE_ERR_RANGE);
}

int main(void)
{
    test_unconfigured();
    test_invalid_tables();
    test_init();
    test_routing();
    test_delegation();
    test_write_protect();
    test_geometry();
    test_partial_unit();
    test_zero_length();
    return 0;
}
