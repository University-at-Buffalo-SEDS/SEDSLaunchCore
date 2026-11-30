#pragma once
/*
 * Application vector-table validation for execute-in-place slots, the
 * generic form of H7-Prototype Bootloader/platform.c
 * platform_validate_app_vector(): the vector table must be exactly one slot's
 * linked vector table, the initial SP must be 8-byte aligned with SP-1 in a
 * permitted RAM region, and the reset handler must be a Thumb address inside
 * that slot at or after the vector table.
 */
#include "launchcore/drivers/region.h"

typedef struct {
    uint32_t vector_table; /* e.g. slot base + 0x400 */
    uint32_t slot_base;
    uint32_t slot_size;
} launchcore_app_slot_t;

static inline bool launchcore_app_vector_ok(const launchcore_app_slot_t *slots, uint32_t slot_count,
                                            const launchcore_region_t *stack, uint32_t stack_count,
                                            uint32_t vector, uint32_t sp, uint32_t reset)
{
    const launchcore_app_slot_t *s = 0;
    for (uint32_t i = 0; i < slot_count; ++i) {
        if (slots[i].vector_table == vector) {
            s = &slots[i];
            break;
        }
    }
    if (s == 0 || vector < s->slot_base || vector - s->slot_base >= s->slot_size) return false;
    const launchcore_region_t code = {vector, s->slot_size - (vector - s->slot_base)};
    return launchcore_regions_contain(stack, stack_count, sp - 1u, 1u) && (sp & 7u) == 0u &&
           (reset & 1u) != 0u && launchcore_region_contains(&code, reset & ~1u, 1u);
}
