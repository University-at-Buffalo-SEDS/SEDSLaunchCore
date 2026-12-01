/*
 * Software CRC-32 (zlib/IEEE), the portable default. crc32_stm32.c is the
 * STM32 CRC-unit replacement with the same API and results: link exactly one
 * of the two.
 */
#include "launchcore/image.h"

#include "crc32_software.h"

uint32_t launchcore_crc32_update(uint32_t crc, const void *data, size_t len)
{
    return ~launchcore_crc32_software_raw(~crc, (const uint8_t *)data, len);
}

uint32_t launchcore_crc32(const void *data, size_t len)
{
    return launchcore_crc32_update(0u, data, len);
}

bool launchcore_crc32_self_test(void)
{
    return launchcore_crc32("123456789", 9u) == LAUNCHCORE_CRC32_CHECK_VALUE;
}

bool launchcore_crc32_hardware_active(void)
{
    return false;
}
