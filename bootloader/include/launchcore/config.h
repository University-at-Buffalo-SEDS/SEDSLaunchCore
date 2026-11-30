#pragma once

/*
 * Build-time configuration. Every macro here may be overridden by the board,
 * either with a compiler definition (-DLAUNCHCORE_BOOTLOADER_VERSION=7u) or by
 * defining LAUNCHCORE_CONFIG_FILE to a header that is included first, e.g.
 * -DLAUNCHCORE_CONFIG_FILE='"board_launchcore_config.h"'. Do not shadow this
 * header on the include path; new options are added here with defaults.
 * docs/porting_guide.md lists the overridable macros.
 */
#ifdef LAUNCHCORE_CONFIG_FILE
#include LAUNCHCORE_CONFIG_FILE
#endif

/* Version of this bootloader build. Bundles carrying a newer bootloader
 * version are installed; boards must raise it with every bootloader release. */
#ifndef LAUNCHCORE_BOOTLOADER_VERSION
#define LAUNCHCORE_BOOTLOADER_VERSION 1u
#endif

/* Boot attempts a pending image gets before it is rejected. */
#ifndef LAUNCHCORE_DEFAULT_MAX_BOOT_ATTEMPTS
#define LAUNCHCORE_DEFAULT_MAX_BOOT_ATTEMPTS 3u
#endif

/* Storage routing driver (storage_route.c, opt-in): erase sectors tracked by
 * all LAUNCHCORE_STORAGE_ROUTE_LAZY_ERASE routes together. Costs two bits of
 * RAM per sector, only in builds that compile storage_route.c. The default
 * covers 64 MiB of 256 KiB sectors. */
#ifndef LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS
#define LAUNCHCORE_STORAGE_LAZY_MAX_SECTORS 256u
#endif
