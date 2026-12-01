#pragma once
/*
 * Bitwise CRC-32 (zlib/IEEE 802.3: polynomial 0x04C11DB7 reflected, i.e.
 * 0xEDB88320, init 0xFFFFFFFF, xor-out 0xFFFFFFFF) on the raw register: the
 * caller applies the inversions. Internal to crc32.c and crc32_stm32.c, which
 * uses it as its fallback and self-test reference.
 */
#include <stddef.h>
#include <stdint.h>

static inline uint32_t launchcore_crc32_software_raw(uint32_t raw, const uint8_t *bytes, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        raw ^= bytes[i];
        for (uint32_t bit = 0; bit < 8u; ++bit) {
            uint32_t mask = 0u - (raw & 1u);
            raw = (raw >> 1u) ^ (0xEDB88320u & mask);
        }
    }
    return raw;
}
