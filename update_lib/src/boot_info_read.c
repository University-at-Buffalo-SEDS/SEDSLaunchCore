#include "launchcore/boot_info.h"
#include <string.h>

launchcore_boot_info_status_t launchcore_boot_info_parse(const void *src, size_t capacity,
    launchcore_boot_info_t *out)
{
    if (src == NULL || out == NULL) return LAUNCHCORE_BOOT_INFO_ERR_ARG;
    if (capacity < LAUNCHCORE_BOOT_INFO_SIZE_V1_0) return LAUNCHCORE_BOOT_INFO_ERR_SIZE;
    const uint8_t *bytes = (const uint8_t *)src;
    launchcore_boot_info_t head;
    memcpy(&head, bytes, LAUNCHCORE_BOOT_INFO_SIZE_V1_0);
    if (head.magic != LAUNCHCORE_BOOT_INFO_MAGIC) return LAUNCHCORE_BOOT_INFO_ERR_MAGIC;
    if (head.version_major != LAUNCHCORE_BOOT_INFO_VERSION_MAJOR) return LAUNCHCORE_BOOT_INFO_ERR_VERSION;
    if (head.size < LAUNCHCORE_BOOT_INFO_SIZE_V1_0 || head.size > capacity) {
        return LAUNCHCORE_BOOT_INFO_ERR_SIZE;
    }
    if (launchcore_boot_info_crc(bytes, head.size) != head.crc32) return LAUNCHCORE_BOOT_INFO_ERR_CRC;
    size_t known = head.size < sizeof(*out) ? head.size : sizeof(*out);
    memset(out, 0, sizeof(*out));
    memcpy(out, bytes, known);
    return LAUNCHCORE_BOOT_INFO_OK;
}

launchcore_boot_info_status_t launchcore_boot_info_read(launchcore_boot_info_t *out)
{
    return launchcore_boot_info_parse(LAUNCHCORE_BOOT_INFO_LOCATION, LAUNCHCORE_BOOT_INFO_REGION_SIZE, out);
}

bool launchcore_boot_info_has_field(const launchcore_boot_info_t *info, size_t end_offset)
{
    return info != NULL && end_offset <= info->size && end_offset <= sizeof(*info);
}

bool launchcore_boot_info_get_board_data(const launchcore_boot_info_t *info, uint32_t tag,
    void *data, size_t len)
{
    if (info == NULL || info->board_tag != tag || tag == 0u) return false;
    if (len > sizeof(info->board_data) || (data == NULL && len != 0u)) return false;
    if (len != 0u) memcpy(data, info->board_data, len);
    return true;
}
