/* A board without thermal fields (LAUNCHCORE_BOOT_INFO_THERMAL_FIELDS=0) and a
 * 96-byte reservation: it still builds, and publishes the 1.0 block (minor 0,
 * 96 bytes) as before 3.3.0. */
#include "launchcore/boot_info.h"
#include "launchcore/platform.h"
#include <assert.h>
#include <string.h>

_Static_assert(LAUNCHCORE_BOOT_INFO_REGION_SIZE == 96u, "built with a 96-byte region");
_Static_assert(!LAUNCHCORE_BOOT_INFO_THERMAL_FIELDS, "built without thermal fields");

_Alignas(8) uint8_t __launchcore_boot_info_start[LAUNCHCORE_BOOT_INFO_REGION_SIZE + 8u];

uint32_t platform_get_reset_reason(void)
{
    return 0u;
}

int main(void)
{
    memset(__launchcore_boot_info_start, 0xEE, sizeof(__launchcore_boot_info_start));
    launchcore_boot_info_t info;
    launchcore_boot_info_init(&info);
    info.board_tag = 0x12345678u;
    /* Even with room for 1.1, no thermal fields means the 1.0 block. */
    _Alignas(8) uint8_t big[128];
    launchcore_boot_info_t out;
    assert(launchcore_boot_info_write(big, sizeof(big), &info));
    assert(launchcore_boot_info_parse(big, sizeof(big), &out) == LAUNCHCORE_BOOT_INFO_OK);
    assert(out.size == LAUNCHCORE_BOOT_INFO_SIZE_V1_0 && out.version_minor == 0u);
    assert(out.board_tag == 0x12345678u);
    /* The region itself: 96 bytes, nothing written past it. */
    assert(launchcore_boot_info_write(__launchcore_boot_info_start, LAUNCHCORE_BOOT_INFO_REGION_SIZE, &info));
    assert(__launchcore_boot_info_start[96] == 0xEEu);
    assert(launchcore_boot_info_parse(__launchcore_boot_info_start, LAUNCHCORE_BOOT_INFO_REGION_SIZE, &out) ==
        LAUNCHCORE_BOOT_INFO_OK);
    assert(out.size == LAUNCHCORE_BOOT_INFO_SIZE_V1_0 && out.version_minor == 0u);
    assert(!launchcore_boot_info_has_field(&out, LAUNCHCORE_BOOT_INFO_SIZE_V1_1));
    /* Too small for even 1.0. */
    assert(!launchcore_boot_info_write(big, LAUNCHCORE_BOOT_INFO_SIZE_V1_0 - 8u, &info));
    return 0;
}
