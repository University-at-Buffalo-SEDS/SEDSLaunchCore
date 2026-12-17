#include "launchcore/boot_info.h"
#include "launchcore/platform.h"
#if LAUNCHCORE_BOOTLOADER_COPIES
#include "launchcore/bootloader_copies.h"
#endif
#include <string.h>

void launchcore_boot_info_init(launchcore_boot_info_t *info)
{
    memset(info, 0, sizeof(*info));
    info->magic = LAUNCHCORE_BOOT_INFO_MAGIC;
    info->version_major = (uint8_t)LAUNCHCORE_BOOT_INFO_VERSION_MAJOR;
    info->version_minor = (uint8_t)LAUNCHCORE_BOOT_INFO_VERSION_MINOR;
    info->size = (uint16_t)sizeof(*info);
    info->bootloader_version = LAUNCHCORE_BOOTLOADER_VERSION;
    info->booted_slot = (uint8_t)LAUNCHCORE_SLOT_NONE;
}

void launchcore_boot_info_set_boot(launchcore_boot_info_t *info, const launchcore_metadata_t *md,
    launchcore_slot_id_t slot, bool trial, const launchcore_image_header_t *header)
{
    info->booted_slot = (uint8_t)slot;
    info->boot_flags = 0u;
    if (trial) info->boot_flags |= LAUNCHCORE_BOOT_INFO_FLAG_TRIAL;
    if (md != NULL) {
        if (launchcore_metadata_slot_state(md, slot) == LAUNCHCORE_SLOT_CONFIRMED) {
            info->boot_flags |= LAUNCHCORE_BOOT_INFO_FLAG_CONFIRMED;
        }
        info->boot_attempts = md->boot_attempts;
        info->max_boot_attempts = md->max_boot_attempts;
    }
    if (header != NULL) {
        if ((header->image_flags & LAUNCHCORE_IMAGE_FLAG_XIP) != 0u) {
            info->boot_flags |= LAUNCHCORE_BOOT_INFO_FLAG_XIP;
        }
        info->image_version = launchcore_image_packed_version(header);
        info->slot_base_addr = header->slot_base_addr;
        info->vector_table_addr = header->vector_table_addr;
    }
}

bool launchcore_boot_info_set_board_data(launchcore_boot_info_t *info, uint32_t tag,
    const void *data, size_t len)
{
    if (len > sizeof(info->board_data) || (data == NULL && len != 0u)) return false;
    memset(info->board_data, 0, sizeof(info->board_data));
    if (len != 0u) memcpy(info->board_data, data, len);
    info->board_tag = tag;
    return true;
}

bool launchcore_boot_info_write(void *dst, size_t capacity, launchcore_boot_info_t *info)
{
    if (dst == NULL || info == NULL || capacity < sizeof(*info)) return false;
    info->size = (uint16_t)sizeof(*info);
    info->crc32 = 0u;
    info->crc32 = launchcore_boot_info_crc(info, sizeof(*info));
    memcpy(dst, info, sizeof(*info));
    return true;
}

void launchcore_boot_info_publish(const launchcore_metadata_t *md, launchcore_slot_id_t slot,
    bool trial, const launchcore_image_header_t *header)
{
    launchcore_boot_info_t info;
    launchcore_boot_info_init(&info);
    launchcore_boot_info_set_boot(&info, md, slot, trial, header);
    info.reset_reason = platform_get_reset_reason();
#if LAUNCHCORE_BOOTLOADER_COPIES
    const launchcore_bootloader_copies_t copies = launchcore_bootloader_copies_started();
    if (copies.running >= 0) {
        info.boot_flags |= LAUNCHCORE_BOOT_INFO_FLAG_TWO_COPIES;
        if (copies.running == 1) info.boot_flags |= LAUNCHCORE_BOOT_INFO_FLAG_COPY_B;
        if (copies.trial) info.boot_flags |= LAUNCHCORE_BOOT_INFO_FLAG_COPY_TRIAL;
    }
#endif
#if LAUNCHCORE_BOOT_INFO_PLATFORM_HOOK
    platform_boot_info_fill(&info);
#endif
    (void)launchcore_boot_info_write(LAUNCHCORE_BOOT_INFO_LOCATION, LAUNCHCORE_BOOT_INFO_REGION_SIZE, &info);
}
