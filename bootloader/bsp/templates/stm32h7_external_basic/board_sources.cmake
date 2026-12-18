# Extra sources for the stm32h7_external_basic template, included by the
# top-level CMakeLists.txt. Firmware builds get the register-level STM32H7
# drivers when the CMSIS device headers are supplied:
#
#   -DLAUNCHCORE_STM32H7_CMSIS_INCLUDE_DIRS="<Drivers>/CMSIS/Device/ST/STM32H7xx/Include;<Drivers>/CMSIS/Include"
#   -DLAUNCHCORE_STM32H7_DEVICE=STM32H735xx   (default)
#
# Otherwise (host builds, or no CMSIS) the same flow builds against the null
# HyperBus port and internal-flash ops. The same CMSIS directories also select
# the CRC-unit CRC-32 (LAUNCHCORE_CRC32_BACKEND=auto in the top-level CMake).
set(LAUNCHCORE_STM32H7_CMSIS_INCLUDE_DIRS "" CACHE STRING
    "CMSIS include directories (device + core) for the STM32H7 template's register-level drivers")
set(LAUNCHCORE_STM32H7_DEVICE "STM32H735xx" CACHE STRING
    "CMSIS device macro for the STM32H7 template")

set(_lc_drivers "${CMAKE_CURRENT_SOURCE_DIR}/bootloader/drivers")
set(_lc_h7_storage
  "${CMAKE_CURRENT_SOURCE_DIR}/bootloader/src/storage_route.c"
  "${_lc_drivers}/hyperbus/hyperbus_flash.c"
  "${_lc_drivers}/hyperbus/hyperflash_storage.c"
  "${_lc_drivers}/stm32h7/stm32h7_flash_storage.c")
set(_lc_h7_platform
  "${_lc_drivers}/hyperbus/hyperbus_ram.c"
  "${_lc_drivers}/common/selfupdate.c"
  "${_lc_drivers}/cortex_m/dwt_tick.c"
  "${_lc_drivers}/cortex_m/cortex_m7_cache.c"
  "${_lc_drivers}/stm32h7/stm32h7_thermal.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/bootloader/src/thermal_boot.c")

if(CMAKE_SYSTEM_NAME STREQUAL "Generic" AND LAUNCHCORE_STM32H7_CMSIS_INCLUDE_DIRS)
  list(APPEND _lc_h7_storage
    "${_lc_drivers}/stm32h7/hyperbus_stm32h7.c"
    "${_lc_drivers}/stm32h7/stm32h7_flash_hw.c")
  list(APPEND _lc_h7_platform "${_lc_drivers}/stm32h7/stm32h7_selfupdate.c")
  list(APPEND LAUNCHCORE_BOARD_INCLUDE_DIRS ${LAUNCHCORE_STM32H7_CMSIS_INCLUDE_DIRS})
  list(APPEND LAUNCHCORE_BOARD_DEFINITIONS ${LAUNCHCORE_STM32H7_DEVICE} LAUNCHCORE_STM32H7_HW=1)
  message(STATUS "stm32h7_external_basic: register-level STM32H7 drivers (${LAUNCHCORE_STM32H7_DEVICE})")
else()
  list(APPEND _lc_h7_storage
    "${_lc_drivers}/hyperbus/hyperbus_port_none.c"
    "${_lc_drivers}/stm32h7/stm32h7_flash_hw_none.c")
endif()

list(APPEND LAUNCHCORE_BOARD_STORAGE_SOURCES ${_lc_h7_storage})
list(APPEND LAUNCHCORE_BOARD_SOURCES ${_lc_h7_storage} ${_lc_h7_platform})
