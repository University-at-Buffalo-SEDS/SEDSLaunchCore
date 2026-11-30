/* HyperRAM bring-up for the STM32H7 HyperBus template: CR0 + memory test on
 * OCTOSPI2 through launchcore/drivers/hyperbus.h (H7 Prototype defaults:
 * IS66WVH64M8, CR0 0x8F1F, 6-clock fixed latency). The result is reported in
 * g_hb_ram and handed to the application through the boot facts. */
#include "board_config.h"
#include "launchcore/drivers/hyperbus.h"

/* Board hook: bring up the HyperRAM controller (clock, OCTOSPIM port, DCRx,
 * pins); the H7 Prototype uses the CubeMX MX_OCTOSPI2_Init(). */
__attribute__((weak)) bool launchcore_board_hyperram_controller_init(void)
{
    return false;
}

bool launchcore_template_hyperram_init(void)
{
    static const hb_ram_params_t params = HB_RAM_PARAMS_IS66WVH64M8;
    if (!launchcore_board_hyperram_controller_init()) return false;
    return hb_ram_configure(&params) == HB_OK;
}
