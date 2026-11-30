/*
 * Device hooks of the XIP flash writer bound to a HyperBus/OCTOSPI HyperFlash
 * driver with the hb_flash_* interface of H7-Prototype Bootloader/hyperbus.h.
 *
 * The driver's HB_FASTCODE functions must be placed in the same section as
 * LAUNCHCORE_XIP_FASTCODE (define HB_FASTCODE to LAUNCHCORE_XIP_FASTCODE for
 * the driver source in the application build). Each wrapper compiles to a
 * tail branch inside that section.
 *
 * LAUNCHCORE_XIP_HYPERBUS_HEADER selects the driver header.
 */
#include "launchcore/xip_flash_writer.h"

#ifndef LAUNCHCORE_XIP_HYPERBUS_HEADER
#define LAUNCHCORE_XIP_HYPERBUS_HEADER "launchcore/drivers/hyperbus.h"
#endif
#include LAUNCHCORE_XIP_HYPERBUS_HEADER

_Static_assert((int)HB_OK == (int)LAUNCHCORE_XIP_OK && (int)HB_ERR_TIMEOUT == (int)LAUNCHCORE_XIP_ERR_TIMEOUT &&
                   (int)HB_ERR_PROGRAM == (int)LAUNCHCORE_XIP_ERR_PROGRAM &&
                   (int)HB_ERR_ERASE == (int)LAUNCHCORE_XIP_ERR_ERASE &&
                   (int)HB_ERR_LOCKED == (int)LAUNCHCORE_XIP_ERR_LOCKED &&
                   (int)HB_ERR_ARG == (int)LAUNCHCORE_XIP_ERR_ARG &&
                   (int)HB_ERR_PROBE == (int)LAUNCHCORE_XIP_ERR_PROBE &&
                   (int)HB_ERR_VERIFY == (int)LAUNCHCORE_XIP_ERR_VERIFY &&
                   (int)HB_BUSY == (int)LAUNCHCORE_XIP_BUSY,
               "hb_status_t and launchcore_xip_status_t must match");
_Static_assert(HB_SR_DRB == LAUNCHCORE_XIP_SR_DRB && HB_SR_ESSB == LAUNCHCORE_XIP_SR_ESSB &&
                   HB_SR_ESB == LAUNCHCORE_XIP_SR_ESB && HB_SR_PSB == LAUNCHCORE_XIP_SR_PSB &&
                   HB_SR_WBASB == LAUNCHCORE_XIP_SR_WBASB && HB_SR_PSSB == LAUNCHCORE_XIP_SR_PSSB &&
                   HB_SR_SLSB == LAUNCHCORE_XIP_SR_SLSB,
               "HyperFlash status bits must match");

LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_enter_mmap(void)
{
    hb_flash_enter_mmap();
}

LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_exit_mmap(void)
{
    hb_flash_exit_mmap();
}

LAUNCHCORE_XIP_FASTCODE uint16_t launchcore_xip_dev_read_status(void)
{
    return hb_flash_read_status();
}

LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_clear_status(void)
{
    hb_flash_clear_status();
}

LAUNCHCORE_XIP_FASTCODE launchcore_xip_status_t launchcore_xip_dev_wait_ready(uint32_t timeout_cycles,
                                                                              uint16_t *status_out)
{
    return (launchcore_xip_status_t)hb_flash_wait_ready(timeout_cycles, status_out);
}

LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_erase_start(uint32_t offset)
{
    hb_flash_erase_start(offset);
}

LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_erase_suspend(void)
{
    hb_flash_erase_suspend();
}

LAUNCHCORE_XIP_FASTCODE void launchcore_xip_dev_erase_resume(void)
{
    hb_flash_erase_resume();
}

LAUNCHCORE_XIP_FASTCODE launchcore_xip_status_t launchcore_xip_dev_program_page(uint32_t offset,
                                                                                const uint8_t *data,
                                                                                uint32_t len)
{
    return (launchcore_xip_status_t)hb_flash_program_page(offset, data, len);
}
