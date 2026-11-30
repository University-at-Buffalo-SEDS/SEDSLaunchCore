/* Single-bank bootloader self-update sequencing; see launchcore/drivers/selfupdate.h. */
#include "launchcore/drivers/selfupdate.h"

#include "launchcore/image.h"

#include <stddef.h>
#include <string.h>

launchcore_selfupdate_status_t launchcore_selfupdate_prepare(const launchcore_selfupdate_request_t *req,
                                                             launchcore_selfupdate_plan_t *plan)
{
    if (req == NULL || plan == NULL || plan->image == NULL || req->source == NULL ||
        plan->word_bytes == 0u || (plan->word_bytes % 4u) != 0u ||
        (plan->capacity % plan->word_bytes) != 0u)
        return LAUNCHCORE_SELFUPDATE_ERR_SIZE;
    if (req->size == 0u || req->size > plan->capacity) return LAUNCHCORE_SELFUPDATE_ERR_SIZE;
    if (!launchcore_region_contains(&req->staging, req->source_addr, req->size))
        return LAUNCHCORE_SELFUPDATE_ERR_SOURCE_RANGE;

    memset(plan->image, 0xFF, plan->capacity);
    memcpy(plan->image, req->source, req->size);

    /* Sanity: a Cortex-M vector table for the bootloader region. */
    if (req->size < 8u) return LAUNCHCORE_SELFUPDATE_ERR_VECTOR;
    const uint32_t sp = plan->image[0];
    const uint32_t reset = plan->image[1];
    if (!launchcore_regions_contain(req->stack, req->stack_count, sp - 1u, 1u) ||
        !launchcore_region_contains(&req->bootloader, reset & ~1u, 1u))
        return LAUNCHCORE_SELFUPDATE_ERR_VECTOR;

    /* The RAM copy is what gets programmed: re-check it against the staged
     * source before the erase makes the old bootloader unrecoverable. */
    if (launchcore_crc32(plan->image, req->size) != launchcore_crc32(req->source, req->size))
        return LAUNCHCORE_SELFUPDATE_ERR_COPY;

    plan->size = req->size;
    if (plan->attempts == 0u) plan->attempts = 1u;
    return LAUNCHCORE_SELFUPDATE_OK;
}

LAUNCHCORE_RAMFUNC static bool program_and_verify(const launchcore_selfupdate_plan_t *plan,
                                                  const launchcore_selfupdate_ops_t *ops)
{
    if (!ops->begin(ops->ctx)) return false;
    if (!ops->erase(ops->ctx)) return false;
    ops->program_begin(ops->ctx);
    const uint32_t words_per = plan->word_bytes / 4u;
    const uint32_t total = (plan->size + plan->word_bytes - 1u) / plan->word_bytes * words_per;
    bool ok = true;
    for (uint32_t i = 0; i < total; i += words_per) {
        if (!ops->program_word(ops->ctx, i * 4u, &plan->image[i])) {
            ok = false;
            break;
        }
    }
    if (!ops->end(ops->ctx)) ok = false;
    if (!ok) return false;
    ops->invalidate(ops->ctx);
    const uint8_t *img = (const uint8_t *)plan->image;
    for (uint32_t i = 0; i < plan->size; ++i)
        if (plan->target[i] != img[i]) return false;
    return true;
}

LAUNCHCORE_RAMFUNC void launchcore_selfupdate_commit(const launchcore_selfupdate_plan_t *plan,
                                                     const launchcore_selfupdate_ops_t *ops)
{
    const uint32_t attempts = plan->attempts == 0u ? 1u : plan->attempts;
    for (uint32_t a = 0; a < attempts; ++a) {
        ops->feed_watchdog(ops->ctx);
        if (program_and_verify(plan, ops)) break;
    }
    ops->reset(ops->ctx);
    for (;;) {
    }
}
