#pragma once
/* Address-range helpers shared by the optional storage backends. */
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t base;
    uint32_t size;
} launchcore_region_t;

/* [addr, addr+len) lies inside r (overflow safe; len 0 at the end is inside). */
static inline bool launchcore_region_contains(const launchcore_region_t *r, uint32_t addr,
                                              uint32_t len)
{
    return len <= r->size && addr >= r->base && addr - r->base <= r->size - len;
}

/* [addr, addr+len) lies entirely inside one of the regions. */
static inline bool launchcore_regions_contain(const launchcore_region_t *regions, uint32_t count,
                                              uint32_t addr, uint32_t len)
{
    for (uint32_t i = 0; i < count; ++i)
        if (launchcore_region_contains(&regions[i], addr, len)) return true;
    return false;
}
