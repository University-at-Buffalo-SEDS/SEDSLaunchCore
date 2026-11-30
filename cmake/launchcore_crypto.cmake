# Optional LaunchCore crypto sources and helpers. Included by
# cmake/launchcore_stm32.cmake and the top-level CMakeLists.txt; boards with
# their own CMake can include it directly.
#
#   LAUNCHCORE_SHA256_SOFTWARE_SOURCE   default software SHA-256 (sha256.c)
#   LAUNCHCORE_SHA256_STM32_HAL_SOURCE  STM32 HASH-peripheral SHA-256; use it
#                                       *instead of* sha256.c (for boards with
#                                       a LAUNCHCORE_HARDWARE_SHA256_SOURCE
#                                       hook, set that variable to this path)
include_guard(GLOBAL)

get_filename_component(_LAUNCHCORE_CRYPTO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(LAUNCHCORE_SHA256_SOFTWARE_SOURCE "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/sha256.c")
set(LAUNCHCORE_SHA256_STM32_HAL_SOURCE "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/sha256_stm32_hal.c")

