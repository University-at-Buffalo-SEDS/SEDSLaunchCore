/* LaunchCore's software SHA-256 under fake_sw_* names, so the fake HAL can
 * compute digests in the same program as the backend under test, which
 * defines the real launchcore_sha256_* names. */
#define launchcore_sha256_init fake_sw_sha256_init
#define launchcore_sha256_update fake_sw_sha256_update
#define launchcore_sha256_final fake_sw_sha256_final
#define launchcore_sha256 fake_sw_sha256
#include "../../../bootloader/src/sha256.c"
