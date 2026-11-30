/* Firmware-style storage dispatch: storage.c without the host mock. */
#include "launchcore/metadata.h"
#include "launchcore/storage.h"
#include <assert.h>
#include <string.h>

#ifdef LEGACY_DISPATCH
#include "launchcore/platform.h"
/* Board platform hooks the full core references. */
void platform_system_reset(void) {}
bool platform_verify_bootloader_signature(const uint8_t hash[32], const uint8_t *signature, uint32_t signature_len)
{
    (void)hash;
    (void)signature;
    (void)signature_len;
    return false;
}
bool platform_flash_bootloader_image(uint32_t source_addr, uint32_t image_size)
{
    (void)source_addr;
    (void)image_size;
    return false;
}
#endif

static uint8_t flash[0x4000];
static const launchcore_storage_layout_t layout = {
    .slot_a_base = 0x0000u,
    .slot_a_size = 0x1000u,
    .slot_b_base = 0x1000u,
    .slot_b_size = 0x1000u,
    .metadata0_base = 0x2000u,
    .metadata1_base = 0x3000u,
    .metadata_size = 0x1000u,
};

static launchcore_storage_status_t t_init(void) { memset(flash, 0xFF, sizeof(flash)); return LAUNCHCORE_STORAGE_OK; }
static launchcore_storage_status_t t_erase(uint32_t a, uint32_t l) { memset(flash + a, 0xFF, l); return LAUNCHCORE_STORAGE_OK; }
static launchcore_storage_status_t t_write(uint32_t a, const void *d, uint32_t l) { memcpy(flash + a, d, l); return LAUNCHCORE_STORAGE_OK; }
static launchcore_storage_status_t t_read(uint32_t a, void *d, uint32_t l) { memcpy(d, flash + a, l); return LAUNCHCORE_STORAGE_OK; }
static launchcore_storage_status_t t_mmap(void) { return LAUNCHCORE_STORAGE_OK; }
static bool t_exec(uint32_t a) { return a < sizeof(flash); }
static const launchcore_storage_layout_t *t_layout(void) { return &layout; }
static const launchcore_storage_driver_t driver = {t_init, t_erase, t_write, t_read, t_mmap, t_exec, t_layout};

int main(void)
{
#ifndef LEGACY_DISPATCH
    /* No driver registered: everything fails cleanly, nothing dereferences NULL. */
    assert(launchcore_storage_driver() != NULL);
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_ERR_INIT);
    uint8_t byte;
    assert(launchcore_storage_driver()->read(0u, &byte, 1u) == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(launchcore_storage_driver()->write(0u, &byte, 1u) == LAUNCHCORE_STORAGE_ERR_INIT);
    assert(launchcore_slot_size(LAUNCHCORE_SLOT_A) == 0u);
    launchcore_metadata_t md;
    assert(launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_ERR_STORAGE);
#else
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_ERR_INIT);
#endif
    launchcore_storage_set_driver(&driver);
    assert(launchcore_storage_driver() == &driver);
    assert(launchcore_storage_init() == LAUNCHCORE_STORAGE_OK);
    assert(launchcore_slot_base(LAUNCHCORE_SLOT_B) == 0x1000u);
    launchcore_metadata_t next;
    launchcore_metadata_init_default(&next);
    next.confirmed_slot = LAUNCHCORE_SLOT_B;
    assert(launchcore_metadata_commit(&next) == LAUNCHCORE_METADATA_OK);
    launchcore_metadata_t latest;
    assert(launchcore_metadata_read_latest(&latest) == LAUNCHCORE_METADATA_OK);
    assert(latest.confirmed_slot == LAUNCHCORE_SLOT_B);
    return 0;
}
