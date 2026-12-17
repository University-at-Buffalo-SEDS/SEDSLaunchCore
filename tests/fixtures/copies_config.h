#pragma once
/* test_bootloader_copies.c: the version is a variable, so that one program can
 * play the old and the new bootloader. */
#include <stdint.h>
extern uint32_t test_bootloader_version;
#define LAUNCHCORE_BOOTLOADER_VERSION test_bootloader_version
#define LAUNCHCORE_BOOTLOADER_COPIES 1
#define LAUNCHCORE_BOOT_INFO_ENABLE 1
#define LAUNCHCORE_FIRST_STAGE_HANDOFF_HOST test_handoff
#define LAUNCHCORE_BOOTLOADER_RAM_BASE 0x24000000u
