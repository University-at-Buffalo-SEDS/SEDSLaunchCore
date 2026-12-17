#pragma once
/* Two bootloader copies, seen from the bootloader and the application
 * (docs/two_bootloader_copies.md). Compiled in with LAUNCHCORE_BOOTLOADER_COPIES. */
#include "launchcore/storage.h"
#include <stdbool.h>
#include <stdint.h>

/* Which copy runs: 0 or 1, or -1 when no first stage started this bootloader. */
typedef struct {
    int running;
    bool trial;
} launchcore_bootloader_copies_t;

/* Bootloader: what the first stage left at LAUNCHCORE_FIRST_STAGE_HANDOFF. */
launchcore_bootloader_copies_t launchcore_bootloader_copies_started(void);

/* Application: the same, from the boot-info block. */
launchcore_bootloader_copies_t launchcore_bootloader_copies_from_boot_info(void);

/* Fill bootloader_copy_base and point the bootloader staging area at the copy
 * that does not run. With running < 0 there is no staging area, so that a
 * bootloader update is refused instead of landing on a board it cannot start on. */
void launchcore_bootloader_copies_layout(launchcore_storage_layout_t *layout, uint32_t copy_a, uint32_t copy_b,
                                         uint32_t copy_size, int running);

bool launchcore_bootloader_copy_marked(uint32_t copy_base, uint32_t copy_size, uint32_t mark_offset, uint32_t mark);
bool launchcore_bootloader_copy_mark(uint32_t copy_base, uint32_t copy_size, uint32_t mark_offset, uint32_t mark);

/* Bootloader: the verified image at image_addr may start once on trial. Marks
 * the copy as tried and leaves the request; the caller resets. False if the copy
 * is the running one, has had its trial, or does not hold a startable image. */
bool launchcore_bootloader_copy_request_trial(uint32_t image_addr, uint32_t image_size);

/* Application, once it runs well: keep the running bootloader. Writes one
 * flash word the first time and does nothing afterwards or without copies. */
bool launchcore_bootloader_confirm(void);

/* Application: the other copy may be overwritten. Not while the running one
 * is unconfirmed: the other is then the one to go back to. */
bool launchcore_bootloader_may_update(void);
