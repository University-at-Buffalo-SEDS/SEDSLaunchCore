/*
 * Counting NOR-flash mock backends for the routing-driver tests.
 *
 * MOCK_BACKEND(name, base, size, sector, unit) defines `name_backend`, a
 * launchcore_storage_driver_t over [base, base + size) with:
 *   - NOR semantics: programming only clears bits, and programming a byte that
 *     is not erased is counted in name_dirty_writes (a missed erase);
 *   - per-sector erase counters (name_sector_erases) and call counters;
 *   - sparse storage: bytes are stored inverted, so untouched pages of a large
 *     static array stay unallocated and read as erased (0xFF);
 *   - backend-level checks like a real driver: erases must be sector aligned,
 *     writes unit aligned; the final partial unit is padded with 0xFF.
 * name_init_result and name_mmap_result let tests inject failures.
 */
#pragma once

#include "launchcore/storage.h"
#include <stdint.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define MOCK_UNUSED __attribute__((unused))
#else
#define MOCK_UNUSED
#endif

#define MOCK_BACKEND(name, BASE, SIZE, SECTOR, UNIT)                                                        \
    static uint8_t name##_inv[(SIZE)];                                                                     \
    static uint32_t name##_sector_erases[(SIZE) / (SECTOR)];                                               \
    static uint32_t name##_erase_calls, name##_write_calls, name##_read_calls, name##_init_calls,          \
        name##_mmap_calls, name##_dirty_writes;                                                            \
    static launchcore_storage_status_t name##_init_result = LAUNCHCORE_STORAGE_OK;                         \
    static launchcore_storage_status_t name##_mmap_result = LAUNCHCORE_STORAGE_OK;                         \
    static bool name##_in(uint32_t a, uint32_t n)                                                          \
    {                                                                                                      \
        return a - (BASE) < (SIZE) && n <= (SIZE) - (a - (BASE));                                          \
    }                                                                                                      \
    static launchcore_storage_status_t name##_init(void)                                                   \
    {                                                                                                      \
        ++name##_init_calls;                                                                               \
        return name##_init_result;                                                                         \
    }                                                                                                      \
    static launchcore_storage_status_t name##_erase(uint32_t a, uint32_t n)                                \
    {                                                                                                      \
        ++name##_erase_calls;                                                                              \
        if (n == 0u || !name##_in(a, n) || (a - (BASE)) % (SECTOR) != 0u || n % (SECTOR) != 0u)            \
            return LAUNCHCORE_STORAGE_ERR_RANGE;                                                           \
        memset(&name##_inv[a - (BASE)], 0, n);                                                             \
        for (uint32_t s = (a - (BASE)) / (SECTOR); s < (a - (BASE) + n) / (SECTOR); ++s)                   \
            ++name##_sector_erases[s];                                                                     \
        return LAUNCHCORE_STORAGE_OK;                                                                      \
    }                                                                                                      \
    static launchcore_storage_status_t name##_write(uint32_t a, const void *d, uint32_t n)                 \
    {                                                                                                      \
        ++name##_write_calls;                                                                              \
        if (d == NULL || n == 0u || !name##_in(a, n) || (a - (BASE)) % (UNIT) != 0u)                       \
            return LAUNCHCORE_STORAGE_ERR_RANGE;                                                           \
        const uint8_t *src = d;                                                                            \
        uint32_t padded = (n + (UNIT) - 1u) / (UNIT) * (UNIT);                                             \
        for (uint32_t i = 0; i < padded; ++i) {                                                            \
            uint8_t v = i < n ? src[i] : 0xFFu;                                                            \
            uint8_t *cell = &name##_inv[a - (BASE) + i];                                                   \
            if (*cell != 0u) ++name##_dirty_writes;                                                        \
            *cell = (uint8_t)~((uint8_t)~*cell & v);                                                       \
        }                                                                                                  \
        return LAUNCHCORE_STORAGE_OK;                                                                      \
    }                                                                                                      \
    static launchcore_storage_status_t name##_read(uint32_t a, void *d, uint32_t n)                        \
    {                                                                                                      \
        ++name##_read_calls;                                                                               \
        if (d == NULL || !name##_in(a, n)) return LAUNCHCORE_STORAGE_ERR_RANGE;                            \
        uint8_t *dst = d;                                                                                  \
        for (uint32_t i = 0; i < n; ++i) dst[i] = (uint8_t)~name##_inv[a - (BASE) + i];                    \
        return LAUNCHCORE_STORAGE_OK;                                                                      \
    }                                                                                                      \
    MOCK_UNUSED static launchcore_storage_status_t name##_mmap(void)                                                   \
    {                                                                                                      \
        ++name##_mmap_calls;                                                                               \
        return name##_mmap_result;                                                                         \
    }                                                                                                      \
    MOCK_UNUSED static bool name##_exec(uint32_t a) { return name##_in(a, 4u); }                                       \
    static const launchcore_storage_layout_t *name##_layout(void) { return NULL; }                         \
    static const launchcore_storage_driver_t name##_backend = {                                            \
        name##_init, name##_erase, name##_write, name##_read, name##_mmap, name##_exec, name##_layout,     \
    };                                                                                                     \
    MOCK_UNUSED static void name##_poke(uint32_t a, const void *d, uint32_t n)                                         \
    {                                                                                                      \
        const uint8_t *src = d;                                                                            \
        for (uint32_t i = 0; i < n; ++i) name##_inv[a - (BASE) + i] = (uint8_t)~src[i];                    \
    }                                                                                                      \
    MOCK_UNUSED static void name##_reset_counters(void)                                                                \
    {                                                                                                      \
        memset(name##_sector_erases, 0, sizeof(name##_sector_erases));                                     \
        name##_erase_calls = name##_write_calls = name##_read_calls = name##_init_calls =                  \
            name##_mmap_calls = name##_dirty_writes = 0u;                                                  \
    }
