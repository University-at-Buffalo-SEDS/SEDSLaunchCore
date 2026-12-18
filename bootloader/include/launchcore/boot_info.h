#pragma once

/*
 * Bootloader-to-application handoff block (docs/boot_info.md).
 *
 * The bootloader fills one launchcore_boot_info_t just before it jumps and
 * copies it to a no-init RAM location that both images agree on: the linker
 * symbol __launchcore_boot_info_start (reserved NOLOAD by the application
 * script generated with BOOT_INFO_REGION/BOOT_INFO_ADDRESS), or the fixed
 * address LAUNCHCORE_BOOT_INFO_ADDR when the board defines it. The
 * application validates it with launchcore_boot_info_read().
 *
 * Compatibility: readers accept any block with the same major version whose
 * size is at least the 1.0 size, so a newer minor version may append fields
 * (covered by size and the CRC) without breaking older applications. A field
 * added in a later minor version is present only when
 * launchcore_boot_info_has_field() says so.
 */

#include "launchcore/config.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LAUNCHCORE_BOOT_INFO_MAGIC 0x4942434Cu /* "LCBI" in memory order */
#define LAUNCHCORE_BOOT_INFO_VERSION_MAJOR 1u
#define LAUNCHCORE_BOOT_INFO_VERSION_MINOR 1u
#define LAUNCHCORE_BOOT_INFO_BOARD_DATA_SIZE 32u

/* boot_flags */
#define LAUNCHCORE_BOOT_INFO_FLAG_TRIAL (1u << 0)     /* pending image on a counted trial boot */
#define LAUNCHCORE_BOOT_INFO_FLAG_CONFIRMED (1u << 1) /* booted slot is the confirmed image */
#define LAUNCHCORE_BOOT_INFO_FLAG_XIP (1u << 2)       /* image executes in place */

/* Two bootloader copies (launchcore/bootloader_copies.h); all zero without. */
#define LAUNCHCORE_BOOT_INFO_FLAG_TWO_COPIES (1u << 3) /* a first stage started the bootloader */
#define LAUNCHCORE_BOOT_INFO_FLAG_COPY_B (1u << 4)     /* copy B runs, else A */
#define LAUNCHCORE_BOOT_INFO_FLAG_COPY_TRIAL (1u << 5) /* on its trial start */

/* ext_mem_flags: bits 0..15 are LaunchCore's, bits 16..31 are board-defined. */
#define LAUNCHCORE_BOOT_INFO_EXT_RAM_OK (1u << 0)
#define LAUNCHCORE_BOOT_INFO_EXT_FLASH_OK (1u << 1)
#define LAUNCHCORE_BOOT_INFO_EXT_BOARD_SHIFT 16u

typedef struct {
    uint32_t magic;              /* LAUNCHCORE_BOOT_INFO_MAGIC */
    uint8_t version_major;       /* incompatible layout changes */
    uint8_t version_minor;       /* appended fields only */
    uint16_t size;               /* bytes written, all covered by crc32 */
    uint32_t crc32;              /* launchcore_crc32 of [0, size) with this field zero */
    uint32_t bootloader_version; /* LAUNCHCORE_BOOTLOADER_VERSION */
    uint32_t reset_reason;       /* platform_get_reset_reason() */
    uint8_t booted_slot;         /* launchcore_slot_id_t */
    uint8_t boot_flags;          /* LAUNCHCORE_BOOT_INFO_FLAG_* */
    uint8_t boot_attempts;       /* metadata boot_attempts, including this boot */
    uint8_t max_boot_attempts;   /* metadata max_boot_attempts */
    uint32_t image_version;      /* launchcore_image_packed_version() */
    uint32_t slot_base_addr;     /* image header slot_base_addr */
    uint32_t vector_table_addr;  /* image header vector_table_addr */
    uint32_t ext_mem_flags;      /* LAUNCHCORE_BOOT_INFO_EXT_* */
    uint32_t board_tag;          /* identifies board_data's layout; 0 = unused */
    uint8_t board_data[LAUNCHCORE_BOOT_INFO_BOARD_DATA_SIZE];
    uint32_t reserved[5];        /* zero */
    /* ---- 1.1: thermal protection (launchcore/thermal.h); present when
     * launchcore_boot_info_has_field(info, LAUNCHCORE_BOOT_INFO_SIZE_V1_1),
     * meaningful when thermal_flags has LAUNCHCORE_THERMAL_FLAG_ACTIVE. */
    int16_t thermal_temp_dc;     /* last reading, tenths of a degree C; INT16_MIN = unreadable */
    int16_t thermal_max_dc;      /* hottest reading in the bootloader; INT16_MIN = none */
    uint8_t thermal_step;        /* governor step when the bootloader finished (it jumps at full speed) */
    uint8_t thermal_steps;       /* steps of the bootloader's model, 0 = not reported */
    uint8_t thermal_flags;       /* LAUNCHCORE_THERMAL_FLAG_* */
    uint8_t thermal_reserved;    /* zero; future minor versions append after this */
} launchcore_boot_info_t;

#define LAUNCHCORE_BOOT_INFO_SIZE_V1_0 96u
#define LAUNCHCORE_BOOT_INFO_SIZE_V1_1 104u

_Static_assert(sizeof(launchcore_boot_info_t) == LAUNCHCORE_BOOT_INFO_SIZE_V1_1,
               "launchcore_boot_info_t 1.1 layout is 104 bytes");
_Static_assert(offsetof(launchcore_boot_info_t, thermal_temp_dc) == LAUNCHCORE_BOOT_INFO_SIZE_V1_0,
               "1.1 fields follow the 1.0 layout");
_Static_assert(offsetof(launchcore_boot_info_t, crc32) == 8u, "crc32 offset");
_Static_assert(offsetof(launchcore_boot_info_t, board_data) == 44u, "board_data offset");
/* A 96-byte region still works: the writer then stores the 1.0 part. */
_Static_assert(LAUNCHCORE_BOOT_INFO_SIZE_V1_0 <= LAUNCHCORE_BOOT_INFO_REGION_SIZE,
               "LAUNCHCORE_BOOT_INFO_REGION_SIZE is smaller than the 1.0 block");

typedef enum {
    LAUNCHCORE_BOOT_INFO_OK = 0,
    LAUNCHCORE_BOOT_INFO_ERR_ARG,
    LAUNCHCORE_BOOT_INFO_ERR_MAGIC,
    LAUNCHCORE_BOOT_INFO_ERR_VERSION,
    LAUNCHCORE_BOOT_INFO_ERR_SIZE,
    LAUNCHCORE_BOOT_INFO_ERR_CRC,
} launchcore_boot_info_status_t;

/* The agreed RAM location. */
#ifdef LAUNCHCORE_BOOT_INFO_ADDR
#define LAUNCHCORE_BOOT_INFO_LOCATION ((void *)(uintptr_t)(LAUNCHCORE_BOOT_INFO_ADDR))
#else
extern uint8_t __launchcore_boot_info_start[];
#define LAUNCHCORE_BOOT_INFO_LOCATION ((void *)__launchcore_boot_info_start)
#endif

/* CRC of a block of `size` bytes as stored, with its crc32 field read as zero. */
static inline uint32_t launchcore_boot_info_crc(const void *block, size_t size)
{
    static const uint8_t zero[4] = { 0u, 0u, 0u, 0u };
    const uint8_t *bytes = (const uint8_t *)block;
    uint32_t crc = launchcore_crc32_update(0u, bytes, offsetof(launchcore_boot_info_t, crc32));
    crc = launchcore_crc32_update(crc, zero, sizeof(zero));
    return launchcore_crc32_update(crc, bytes + offsetof(launchcore_boot_info_t, crc32) + 4u,
        size - (offsetof(launchcore_boot_info_t, crc32) + 4u));
}

/* ---- writer (bootloader/src/boot_info.c) */

/* Zero the block and set magic, version and size. */
void launchcore_boot_info_init(launchcore_boot_info_t *info);
/* Fill the boot fields from the metadata and the header of the image about to
 * run; `trial` is true when it is a pending image on a counted boot. */
void launchcore_boot_info_set_boot(launchcore_boot_info_t *info, const launchcore_metadata_t *md,
    launchcore_slot_id_t slot, bool trial, const launchcore_image_header_t *header);
/* Copy board-specific bytes (at most LAUNCHCORE_BOOT_INFO_BOARD_DATA_SIZE) and
 * tag them; unused board_data bytes are zeroed. */
bool launchcore_boot_info_set_board_data(launchcore_boot_info_t *info, uint32_t tag,
    const void *data, size_t len);
/* Compute crc32 and copy the block to `dst` (capacity bytes available). A
 * capacity below the full size but at least the 1.0 size gets the 1.0 part. */
bool launchcore_boot_info_write(void *dst, size_t capacity, launchcore_boot_info_t *info);
/* main.c's single call before the jump (LAUNCHCORE_BOOT_INFO_ENABLE): init,
 * set_boot, reset reason, the board hook when
 * LAUNCHCORE_BOOT_INFO_PLATFORM_HOOK is set, then write to
 * LAUNCHCORE_BOOT_INFO_LOCATION. */
void launchcore_boot_info_publish(const launchcore_metadata_t *md, launchcore_slot_id_t slot,
    bool trial, const launchcore_image_header_t *header);
/* Board hook (LAUNCHCORE_BOOT_INFO_PLATFORM_HOOK=1): set ext_mem_flags and
 * board_data, e.g. probed external-memory parameters. */
void platform_boot_info_fill(launchcore_boot_info_t *info);

/* ---- reader (update_lib/src/boot_info_read.c) */

/* Validate the block at `src` (at most `capacity` readable bytes) and copy the
 * fields this build knows into *out; fields of an older, shorter block read as
 * zero. Rejects a bad magic, another major version, a size below the 1.0 size
 * or above `capacity`, and a CRC mismatch. */
launchcore_boot_info_status_t launchcore_boot_info_parse(const void *src, size_t capacity,
    launchcore_boot_info_t *out);
/* launchcore_boot_info_parse() of LAUNCHCORE_BOOT_INFO_LOCATION with
 * LAUNCHCORE_BOOT_INFO_REGION_SIZE bytes. */
launchcore_boot_info_status_t launchcore_boot_info_read(launchcore_boot_info_t *out);
/* True when the block the writer produced covers [0, end_offset). */
bool launchcore_boot_info_has_field(const launchcore_boot_info_t *info, size_t end_offset);
/* Copy board_data out when its tag matches and len fits. */
bool launchcore_boot_info_get_board_data(const launchcore_boot_info_t *info, uint32_t tag,
    void *data, size_t len);
