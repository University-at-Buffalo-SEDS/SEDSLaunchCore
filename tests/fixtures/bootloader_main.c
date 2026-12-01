/* bootloader/src/main.c as launchcore_test_bootloader_main(), so a test can
 * run the real boot flow with its own launchcore_jump_to_image(). */
#define main launchcore_test_bootloader_main
#include "../../bootloader/src/main.c"
