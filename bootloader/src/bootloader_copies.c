#include "launchcore/bootloader_copies.h"
#include "launchcore/bundle.h"
#include "launchcore/config.h"
#include "launchcore/first_stage.h"
#include "launchcore/read_guard.h"
#include <stddef.h>
#if LAUNCHCORE_BOOT_INFO_ENABLE
#include "launchcore/boot_info.h"
#endif

/* The first stage reads these fields by number, for ever. */
_Static_assert(LAUNCHCORE_BUNDLE_MAGIC == LAUNCHCORE_COPY_HEADER_MAGIC, "frozen by the first stage");
_Static_assert(offsetof(launchcore_bundle_header_t, bootloader_offset) == LAUNCHCORE_COPY_AT_OFFSET, "frozen");
_Static_assert(offsetof(launchcore_bundle_header_t, bootloader_size) == LAUNCHCORE_COPY_AT_SIZE, "frozen");
_Static_assert(offsetof(launchcore_bundle_header_t, bootloader_version) == LAUNCHCORE_COPY_AT_VERSION, "frozen");
_Static_assert(offsetof(launchcore_bundle_header_t, bootloader_crc32) == LAUNCHCORE_COPY_AT_CRC32, "frozen");

#ifdef LAUNCHCORE_FIRST_STAGE_HANDOFF_HOST
extern launchcore_first_stage_handoff_t LAUNCHCORE_FIRST_STAGE_HANDOFF_HOST;
#define HANDOFF ((volatile launchcore_first_stage_handoff_t *)&LAUNCHCORE_FIRST_STAGE_HANDOFF_HOST)
#else
#define HANDOFF ((volatile launchcore_first_stage_handoff_t *)(uintptr_t)LAUNCHCORE_FIRST_STAGE_HANDOFF)
#endif

launchcore_bootloader_copies_t launchcore_bootloader_copies_started(void)
{
    launchcore_bootloader_copies_t c = {-1, false};
    const uint32_t copy = HANDOFF->copy;
    if (HANDOFF->magic == LAUNCHCORE_FIRST_STAGE_STARTED && copy < 2u && HANDOFF->copy_inverted == ~copy) {
        c.running = (int)copy;
        c.trial = HANDOFF->trial == 1u;
    }
    return c;
}

launchcore_bootloader_copies_t launchcore_bootloader_copies_from_boot_info(void)
{
    launchcore_bootloader_copies_t c = {-1, false};
#if LAUNCHCORE_BOOT_INFO_ENABLE
    launchcore_boot_info_t info;
    if (launchcore_boot_info_read(&info) == LAUNCHCORE_BOOT_INFO_OK &&
        (info.boot_flags & LAUNCHCORE_BOOT_INFO_FLAG_TWO_COPIES) != 0u) {
        c.running = (info.boot_flags & LAUNCHCORE_BOOT_INFO_FLAG_COPY_B) != 0u ? 1 : 0;
        c.trial = (info.boot_flags & LAUNCHCORE_BOOT_INFO_FLAG_COPY_TRIAL) != 0u;
    }
#endif
    return c;
}

void launchcore_bootloader_copies_layout(launchcore_storage_layout_t *layout, uint32_t copy_a, uint32_t copy_b,
                                         uint32_t copy_size, int running)
{
    layout->bootloader_copy_base[0] = copy_a;
    layout->bootloader_copy_base[1] = copy_b;
    layout->bootloader_staging_base = running == 0 ? copy_b : copy_a;
    layout->bootloader_staging_size = running < 0 ? 0u : copy_size;
}

bool launchcore_bootloader_copy_marked(uint32_t copy_base, uint32_t copy_size, uint32_t mark_offset, uint32_t mark)
{
    uint32_t words[LAUNCHCORE_COPY_MARK_BYTES / 4u];
    if (mark_offset > copy_size - LAUNCHCORE_COPY_MARK_BYTES) return false;
    const uint32_t mask = launchcore_read_guard_begin();
    const bool read = launchcore_storage_driver()->read(copy_base + mark_offset, words, sizeof(words)) ==
        LAUNCHCORE_STORAGE_OK;
    if (!launchcore_read_guard_end(mask) || !read) return false;
    for (uint32_t i = 0u; i < sizeof(words) / sizeof(words[0]); ++i)
        if (words[i] != mark) return false;
    return true;
}

bool launchcore_bootloader_copy_mark(uint32_t copy_base, uint32_t copy_size, uint32_t mark_offset, uint32_t mark)
{
    uint32_t words[LAUNCHCORE_COPY_MARK_BYTES / 4u];
    if (launchcore_bootloader_copy_marked(copy_base, copy_size, mark_offset, mark)) return true;
    for (uint32_t i = 0u; i < sizeof(words) / sizeof(words[0]); ++i) words[i] = mark;
    /* The driver looks whether the flash word is blank before it writes. */
    const uint32_t mask = launchcore_read_guard_begin();
    const bool written = launchcore_storage_driver()->write(copy_base + mark_offset, words, sizeof(words)) ==
        LAUNCHCORE_STORAGE_OK;
    return launchcore_read_guard_end(mask) && written &&
        launchcore_bootloader_copy_marked(copy_base, copy_size, mark_offset, mark);
}

bool launchcore_bootloader_copy_request_trial(uint32_t image_addr, uint32_t image_size)
{
    const launchcore_bootloader_copies_t now = launchcore_bootloader_copies_started();
    const launchcore_storage_layout_t *layout = launchcore_storage_driver()->layout();
    const uint32_t size = layout->bootloader_staging_size;
    if (now.running < 0 || size == 0u) return false;
    const uint32_t copy = now.running == 0 ? 1u : 0u;
    const uint32_t base = layout->bootloader_copy_base[copy];
    uint32_t vectors[2];
    if (image_addr != base + LAUNCHCORE_COPY_IMAGE_OFFSET || image_size < sizeof(vectors) ||
        image_size > LAUNCHCORE_COPY_IMAGE_MAX(size) ||
        launchcore_storage_driver()->read(image_addr, vectors, sizeof(vectors)) != LAUNCHCORE_STORAGE_OK ||
        (vectors[1] & 1u) == 0u || vectors[1] - LAUNCHCORE_BOOTLOADER_RAM_BASE >= image_size)
        return false;
    if (launchcore_bootloader_copy_marked(base, size, LAUNCHCORE_COPY_TRIED_AT(size), LAUNCHCORE_COPY_TRIED) ||
        !launchcore_bootloader_copy_mark(base, size, LAUNCHCORE_COPY_TRIED_AT(size), LAUNCHCORE_COPY_TRIED))
        return false;
    HANDOFF->copy = copy;
    HANDOFF->copy_inverted = ~copy;
    HANDOFF->trial = 0u;
    HANDOFF->magic = LAUNCHCORE_FIRST_STAGE_REQUEST;
#if LAUNCHCORE_TARGET_CORTEX_M
    __asm volatile("dsb 0xF" ::: "memory");
#endif
    /* RAM with ECC keeps the last words in a write buffer, and a reset throws
     * them away: without this read the request never arrived (measured on an
     * STM32H735, a barrier does not help). */
    const bool stored = HANDOFF->copy == copy && HANDOFF->copy_inverted == ~copy && HANDOFF->trial == 0u &&
        HANDOFF->magic == LAUNCHCORE_FIRST_STAGE_REQUEST;
#if LAUNCHCORE_TARGET_CORTEX_M
    __asm volatile("dsb 0xF" ::: "memory");
#endif
    return stored;
}

bool launchcore_bootloader_may_update(void)
{
    const launchcore_bootloader_copies_t now = launchcore_bootloader_copies_from_boot_info();
    const launchcore_storage_layout_t *layout = launchcore_storage_driver()->layout();
    const uint32_t size = layout->bootloader_staging_size;
    return now.running >= 0 && size != 0u &&
        launchcore_bootloader_copy_marked(layout->bootloader_copy_base[now.running], size,
                                          LAUNCHCORE_COPY_CONFIRMED_AT(size), LAUNCHCORE_COPY_CONFIRMED);
}

bool launchcore_bootloader_confirm(void)
{
    const launchcore_bootloader_copies_t now = launchcore_bootloader_copies_from_boot_info();
    const launchcore_storage_layout_t *layout = launchcore_storage_driver()->layout();
    const uint32_t size = layout->bootloader_staging_size;
    if (now.running < 0 || size == 0u) return true;
    return launchcore_bootloader_copy_mark(layout->bootloader_copy_base[now.running], size,
                                           LAUNCHCORE_COPY_CONFIRMED_AT(size), LAUNCHCORE_COPY_CONFIRMED);
}
