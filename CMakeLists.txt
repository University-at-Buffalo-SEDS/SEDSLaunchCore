cmake_minimum_required(VERSION 3.20)
project(seds_launchcore C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(LAUNCHCORE_BOARD "stm32h7_extflash_example" CACHE STRING "Board port to build")
set(LAUNCHCORE_CPU "" CACHE STRING "ARM Cortex-M CPU for custom STM32 board ports, e.g. cortex-m4, cortex-m7, cortex-m33.")

include(CTest)
include(cmake/launchcore_crypto.cmake)

# SHA-256 used by image validation and bootloader updates. stm32_hal uses the
# STM32 HASH peripheral (bootloader/src/sha256_stm32_hal.c); the HAL include
# directories, HAL HASH sources, and device definition are then required.
set(LAUNCHCORE_SHA256_BACKEND "software" CACHE STRING "SHA-256 implementation: software or stm32_hal")
set_property(CACHE LAUNCHCORE_SHA256_BACKEND PROPERTY STRINGS software stm32_hal)
set(LAUNCHCORE_STM32_HAL_INCLUDE_DIRS "" CACHE STRING "STM32 HAL/CMSIS include directories for LAUNCHCORE_SHA256_BACKEND=stm32_hal")
set(LAUNCHCORE_STM32_HAL_SOURCES "" CACHE STRING "STM32 HAL sources (HASH driver and its dependencies) for LAUNCHCORE_SHA256_BACKEND=stm32_hal")
set(LAUNCHCORE_STM32_HAL_DEFINITIONS "" CACHE STRING "Compile definitions for the STM32 HAL, e.g. STM32H563xx;USE_HAL_DRIVER")
if(LAUNCHCORE_SHA256_BACKEND STREQUAL "software")
  set(_launchcore_sha256_source ${LAUNCHCORE_SHA256_SOFTWARE_SOURCE})
elseif(LAUNCHCORE_SHA256_BACKEND STREQUAL "stm32_hal")
  if(NOT LAUNCHCORE_STM32_HAL_INCLUDE_DIRS)
    message(FATAL_ERROR "LAUNCHCORE_SHA256_BACKEND=stm32_hal requires LAUNCHCORE_STM32_HAL_INCLUDE_DIRS")
  endif()
  set(_launchcore_sha256_source ${LAUNCHCORE_SHA256_STM32_HAL_SOURCE} ${LAUNCHCORE_STM32_HAL_SOURCES})
else()
  message(FATAL_ERROR "LAUNCHCORE_SHA256_BACKEND must be software or stm32_hal (got '${LAUNCHCORE_SHA256_BACKEND}')")
endif()

# Bootloader self-update signature check. none keeps
# platform_verify_bootloader_signature as the board defines it (fail-closed
# templates/weak default). hmac_sha256 links bootloader_signature_hmac.c and a
# key generated from LAUNCHCORE_BOOTLOADER_SIGNING_KEY_FILE (keep it outside
# the repository; create it with tools/sign_bootloader.py keygen).
set(LAUNCHCORE_BOOTLOADER_SIGNATURE "none" CACHE STRING "Bootloader update signature: none or hmac_sha256")
set_property(CACHE LAUNCHCORE_BOOTLOADER_SIGNATURE PROPERTY STRINGS none hmac_sha256)
set(LAUNCHCORE_BOOTLOADER_SIGNING_KEY_FILE "" CACHE FILEPATH "64-hex-digit key file for LAUNCHCORE_BOOTLOADER_SIGNATURE=hmac_sha256")
if(NOT LAUNCHCORE_BOOTLOADER_SIGNATURE MATCHES "^(none|hmac_sha256)$")
  message(FATAL_ERROR "LAUNCHCORE_BOOTLOADER_SIGNATURE must be none or hmac_sha256 (got '${LAUNCHCORE_BOOTLOADER_SIGNATURE}')")
endif()
if(LAUNCHCORE_BOOTLOADER_SIGNATURE STREQUAL "hmac_sha256" AND NOT LAUNCHCORE_BOOTLOADER_SIGNING_KEY_FILE)
  message(FATAL_ERROR "LAUNCHCORE_BOOTLOADER_SIGNATURE=hmac_sha256 requires LAUNCHCORE_BOOTLOADER_SIGNING_KEY_FILE")
endif()

add_library(launchcore_core
  bootloader/src/app_install.c
  bootloader/src/boot_info.c
  bootloader/src/boot_select.c
  bootloader/src/bootloader_update.c
  bootloader/src/bundle.c
  bootloader/src/delta.c
  bootloader/src/crc32.c
  bootloader/src/image_validate.c
  bootloader/src/metadata.c
  bootloader/src/persist.c
  bootloader/src/recovery.c
  bootloader/src/recovery_install.c
  bootloader/src/hmac_sha256.c
  ${_launchcore_sha256_source}
  bootloader/src/storage.c
)
target_include_directories(launchcore_core PUBLIC bootloader/include)
if(LAUNCHCORE_SHA256_BACKEND STREQUAL "stm32_hal")
  target_include_directories(launchcore_core PUBLIC ${LAUNCHCORE_STM32_HAL_INCLUDE_DIRS})
  target_compile_definitions(launchcore_core PUBLIC ${LAUNCHCORE_STM32_HAL_DEFINITIONS})
endif()
# Host builds keep the RAM mock as the default storage driver for tests and
# examples. Firmware builds never link it: a board registers its own driver,
# and unregistered storage fails with LAUNCHCORE_STORAGE_ERR_INIT.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Generic")
  target_sources(launchcore_core PRIVATE bootloader/src/storage_mock.c)
  target_compile_definitions(launchcore_core PRIVATE LAUNCHCORE_STORAGE_MOCK_FALLBACK)
endif()

add_library(launchcore_update_lib
  update_lib/src/boot_info_read.c
  update_lib/src/update_begin.c
  update_lib/src/update_write.c
  update_lib/src/update_finish.c
  update_lib/src/update_abort.c
  update_lib/src/confirm_boot.c
  update_lib/src/update_status.c
  update_lib/src/bundle_update.c
  update_lib/src/delta_update.c
)
target_include_directories(launchcore_update_lib PUBLIC update_lib/include bootloader/include)
target_link_libraries(launchcore_update_lib PUBLIC launchcore_core)

set(LAUNCHCORE_BOARD_PORT_DIR bootloader/boards/${LAUNCHCORE_BOARD})
set(LAUNCHCORE_BSP_TEMPLATE_DIR bootloader/bsp/templates/${LAUNCHCORE_BOARD})
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${LAUNCHCORE_BOARD_PORT_DIR}/platform.c)
  set(LAUNCHCORE_BOARD_DIR ${LAUNCHCORE_BOARD_PORT_DIR})
elseif(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${LAUNCHCORE_BSP_TEMPLATE_DIR}/platform.c)
  set(LAUNCHCORE_BOARD_DIR ${LAUNCHCORE_BSP_TEMPLATE_DIR})
else()
  message(FATAL_ERROR "Unknown LAUNCHCORE_BOARD='${LAUNCHCORE_BOARD}'. Expected bootloader/boards/<name> or bootloader/bsp/templates/<name>.")
endif()
set(LAUNCHCORE_BOARD_SOURCES ${LAUNCHCORE_BOARD_DIR}/platform.c)
set(LAUNCHCORE_BOARD_STORAGE_SOURCES)
foreach(optional_source storage_qspi.c storage_ospi.c storage_spi.c storage_external_flash.c storage_internal_flash.c external_ram.c)
  if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${LAUNCHCORE_BOARD_DIR}/${optional_source})
    list(APPEND LAUNCHCORE_BOARD_SOURCES ${LAUNCHCORE_BOARD_DIR}/${optional_source})
    if(optional_source MATCHES "^storage_")
      list(APPEND LAUNCHCORE_BOARD_STORAGE_SOURCES ${LAUNCHCORE_BOARD_DIR}/${optional_source})
    endif()
  endif()
endforeach()

# Optional per-board fragment for ports built from bootloader/drivers: it may
# append to LAUNCHCORE_BOARD_SOURCES / LAUNCHCORE_BOARD_STORAGE_SOURCES and set
# LAUNCHCORE_BOARD_INCLUDE_DIRS / LAUNCHCORE_BOARD_DEFINITIONS.
set(LAUNCHCORE_BOARD_INCLUDE_DIRS)
set(LAUNCHCORE_BOARD_DEFINITIONS)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${LAUNCHCORE_BOARD_DIR}/board_sources.cmake)
  include(${CMAKE_CURRENT_SOURCE_DIR}/${LAUNCHCORE_BOARD_DIR}/board_sources.cmake)
endif()

add_executable(launchcore_memory_map EXCLUDE_FROM_ALL
  tools/print_memory_map.c
  ${LAUNCHCORE_BOARD_STORAGE_SOURCES}
)
target_include_directories(launchcore_memory_map PRIVATE bootloader/include ${LAUNCHCORE_BOARD_DIR}
  ${LAUNCHCORE_BOARD_INCLUDE_DIRS})
target_compile_definitions(launchcore_memory_map PRIVATE ${LAUNCHCORE_BOARD_DEFINITIONS})

if(CMAKE_SYSTEM_NAME STREQUAL "Generic")
  include(cmake/launchcore_stm32.cmake)
  launchcore_get_stm32_cpu(LAUNCHCORE_INFERRED_CPU "${LAUNCHCORE_BOARD}")
endif()

add_executable(launchcore_bootloader.elf
  bootloader/src/main.c
  bootloader/src/boot_jump.c
  ${LAUNCHCORE_BOARD_SOURCES}
)
target_include_directories(launchcore_bootloader.elf PRIVATE
  bootloader/include
  ${LAUNCHCORE_BOARD_DIR}
  ${LAUNCHCORE_BOARD_INCLUDE_DIRS}
)
target_compile_definitions(launchcore_bootloader.elf PRIVATE ${LAUNCHCORE_BOARD_DEFINITIONS})
target_link_libraries(launchcore_bootloader.elf PRIVATE launchcore_core)
if(LAUNCHCORE_BOOTLOADER_SIGNATURE STREQUAL "hmac_sha256")
  target_sources(launchcore_bootloader.elf PRIVATE ${LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC_SOURCE})
  target_compile_definitions(launchcore_bootloader.elf PRIVATE LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC=1)
  launchcore_add_bootloader_signing_key(TARGET launchcore_bootloader.elf
    KEY_FILE "${LAUNCHCORE_BOOTLOADER_SIGNING_KEY_FILE}")
endif()

add_executable(example_app_external_xip.elf examples/app_external_xip/src/main.c)
target_include_directories(example_app_external_xip.elf PRIVATE update_lib/include)
target_link_libraries(example_app_external_xip.elf PRIVATE launchcore_update_lib)

add_executable(example_app_internal_slot.elf examples/app_internal_slot/src/main.c)
target_include_directories(example_app_internal_slot.elf PRIVATE update_lib/include)
target_link_libraries(example_app_internal_slot.elf PRIVATE launchcore_update_lib)

if(CMAKE_SYSTEM_NAME STREQUAL "Generic")
  foreach(arm_target
      launchcore_core
      launchcore_update_lib
      launchcore_bootloader.elf
      example_app_external_xip.elf
      example_app_internal_slot.elf)
    launchcore_apply_arm_options(${arm_target} ${LAUNCHCORE_INFERRED_CPU})
  endforeach()
endif()

if(BUILD_TESTING)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME cmake_linker_generation
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cmake_integration.py"
            "${CMAKE_CURRENT_SOURCE_DIR}")
  add_test(NAME cmake_slot_linker_generation
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_slot_linker_generation.py"
            "${CMAKE_CURRENT_SOURCE_DIR}")

  add_executable(test_image_header tests/unit/test_image_header.c)
  target_link_libraries(test_image_header PRIVATE launchcore_core)
  add_test(NAME image_header COMMAND test_image_header)

  add_executable(test_metadata tests/unit/test_metadata.c)
  target_link_libraries(test_metadata PRIVATE launchcore_core)
  add_test(NAME metadata COMMAND test_metadata)

  add_executable(test_slot_select tests/unit/test_slot_select.c)
  target_link_libraries(test_slot_select PRIVATE launchcore_core)
  add_test(NAME slot_select COMMAND test_slot_select)

  add_executable(test_streamed_update tests/unit/test_streamed_update.c)
  target_link_libraries(test_streamed_update PRIVATE launchcore_update_lib)
  add_test(NAME streamed_update COMMAND test_streamed_update)

  add_executable(test_ab_slot_safety tests/unit/test_ab_slot_safety.c)
  target_link_libraries(test_ab_slot_safety PRIVATE launchcore_update_lib)
  add_test(NAME ab_slot_safety COMMAND test_ab_slot_safety)

  # storage.c as firmware compiles it (no mock fallback), and a board that
  # still ships its own storage_dispatch.c with every other core source.
  add_executable(test_storage_dispatch tests/unit/test_storage_dispatch.c
    bootloader/src/storage.c bootloader/src/metadata.c bootloader/src/crc32.c)
  target_include_directories(test_storage_dispatch PRIVATE bootloader/include)
  add_test(NAME storage_dispatch COMMAND test_storage_dispatch)

  add_executable(test_legacy_storage_dispatch tests/unit/test_storage_dispatch.c
    tests/fixtures/legacy_storage_dispatch.c
    bootloader/src/app_install.c bootloader/src/boot_select.c bootloader/src/bootloader_update.c
    bootloader/src/bundle.c bootloader/src/delta.c bootloader/src/crc32.c
    bootloader/src/image_validate.c bootloader/src/metadata.c bootloader/src/persist.c
    bootloader/src/recovery.c bootloader/src/recovery_install.c bootloader/src/sha256.c)
  target_include_directories(test_legacy_storage_dispatch PRIVATE bootloader/include)
  target_compile_definitions(test_legacy_storage_dispatch PRIVATE LEGACY_DISPATCH)
  add_test(NAME legacy_storage_dispatch COMMAND test_legacy_storage_dispatch)

  add_executable(test_streamed_bootloader_update tests/unit/test_streamed_bootloader_update.c)
  target_link_libraries(test_streamed_bootloader_update PRIVATE launchcore_core)
  add_test(NAME streamed_bootloader_update COMMAND test_streamed_bootloader_update)

  add_executable(test_persist tests/unit/test_persist.c)
  target_link_libraries(test_persist PRIVATE launchcore_core)
  add_test(NAME persist COMMAND test_persist)

  add_executable(test_persist_strict tests/unit/test_persist_strict.c)
  target_link_libraries(test_persist_strict PRIVATE launchcore_core)
  add_test(NAME persist_strict COMMAND test_persist_strict)

  add_executable(test_persist_strict_write tests/unit/test_persist_strict_write.c)
  target_link_libraries(test_persist_strict_write PRIVATE launchcore_core)
  add_test(NAME persist_strict_write COMMAND test_persist_strict_write)

  add_executable(test_persist_strict_repair tests/unit/test_persist_strict_repair.c)
  target_link_libraries(test_persist_strict_repair PRIVATE launchcore_core)
  add_test(NAME persist_strict_repair COMMAND test_persist_strict_repair)

  add_executable(test_persist_flash_word tests/unit/test_persist_flash_word.c)
  target_link_libraries(test_persist_flash_word PRIVATE launchcore_core)
  add_test(NAME persist_flash_word COMMAND test_persist_flash_word)

  add_executable(test_recovery tests/unit/test_recovery.c)
  target_link_libraries(test_recovery PRIVATE launchcore_core)
  add_test(NAME recovery COMMAND test_recovery)

  add_executable(test_single_slot_install tests/unit/test_single_slot_install.c)
  target_link_libraries(test_single_slot_install PRIVATE launchcore_update_lib)
  add_test(NAME single_slot_install COMMAND test_single_slot_install)

  add_executable(test_delta_update tests/unit/test_delta_update.c)
  target_link_libraries(test_delta_update PRIVATE launchcore_update_lib)
  add_test(NAME delta_update COMMAND test_delta_update)

  # Opt-in routing storage driver: not part of launchcore_core, so each test
  # compiles it in, as a board's source list would.
  add_executable(test_storage_route tests/unit/test_storage_route.c bootloader/src/storage_route.c)
  target_include_directories(test_storage_route PRIVATE bootloader/include)
  add_test(NAME storage_route COMMAND test_storage_route)

  add_executable(test_storage_lazy_erase tests/unit/test_storage_lazy_erase.c bootloader/src/storage_route.c)
  target_link_libraries(test_storage_lazy_erase PRIVATE launchcore_update_lib)
  add_test(NAME storage_lazy_erase COMMAND test_storage_lazy_erase)

  add_executable(test_storage_route_h7 tests/unit/test_storage_route_h7.c bootloader/src/storage_route.c)
  target_link_libraries(test_storage_route_h7 PRIVATE launchcore_update_lib)
  add_test(NAME storage_route_h7 COMMAND test_storage_route_h7)
  # LCRP recovery protocol core: an opt-in source that boards list
  # explicitly. recovery.c is linked as an object so its LCRP-mode build
  # (no launchcore_recovery_run stub) is what the test exercises.
  add_executable(test_recovery_lcrp tests/unit/test_recovery_lcrp.c
    bootloader/src/recovery_lcrp.c bootloader/src/recovery.c)
  target_link_libraries(test_recovery_lcrp PRIVATE launchcore_core)
  target_compile_definitions(test_recovery_lcrp PRIVATE LAUNCHCORE_RECOVERY_LCRP=1)
  add_test(NAME recovery_lcrp
    COMMAND test_recovery_lcrp "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/lcrp_golden.txt")

  # A board with its own launchcore_recovery_run/handle_command still links
  # when it also compiles recovery.c.
  add_executable(test_recovery_override tests/unit/test_recovery_override.c bootloader/src/recovery.c)
  target_link_libraries(test_recovery_override PRIVATE launchcore_core)
  add_test(NAME recovery_override COMMAND test_recovery_override)

  # tools/launchcore_recover.py against the C core over pipes.
  if(UNIX)
    add_executable(lcrp_pipe_device tests/fixtures/lcrp_pipe_device.c
      bootloader/src/recovery_lcrp.c bootloader/src/recovery.c)
    target_link_libraries(lcrp_pipe_device PRIVATE launchcore_core)
    target_compile_definitions(lcrp_pipe_device PRIVATE LAUNCHCORE_RECOVERY_LCRP=1)
    add_test(NAME lcrp_host_tool_crosscheck
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/host/lcrp_crosscheck.py"
              "$<TARGET_FILE:lcrp_pipe_device>" "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/lcrp_golden.txt")
  endif()
  # STM32 HAL SHA-256 backend against a fake HAL built on the software
  # SHA-256: legacy (U5/H7) and current (H5) HAL APIs, and the H7-Prototype
  # board_sha256_lock/unlock hook names.
  set(_launchcore_fake_hal tests/fixtures/fake_stm32_hal)
  foreach(_variant legacy current board_lock)
    set(_target test_sha256_stm32_hal_${_variant})
    add_executable(${_target} tests/unit/test_sha256_stm32_hal.c
      bootloader/src/sha256_stm32_hal.c
      ${_launchcore_fake_hal}/fake_stm32_hal.c
      ${_launchcore_fake_hal}/fake_sw_sha256.c)
    target_include_directories(${_target} PRIVATE bootloader/include ${_launchcore_fake_hal})
    target_compile_definitions(${_target} PRIVATE LAUNCHCORE_STM32_HAL_HEADER="fake_stm32_hal.h")
    if(_variant STREQUAL "current")
      target_compile_definitions(${_target} PRIVATE FAKE_HAL_NEW_API=1)
    else()
      target_compile_definitions(${_target} PRIVATE FAKE_HAL_NEW_API=0)
    endif()
    if(_variant STREQUAL "board_lock")
      target_compile_definitions(${_target} PRIVATE LAUNCHCORE_SHA256_BOARD_LOCK_COMPAT=1)
    endif()
    add_test(NAME sha256_stm32_hal_${_variant} COMMAND ${_target})
  endforeach()

  # Core callers always finish a SHA-256 context, so the hardware backend's
  # lock is released on storage errors and CRC mismatches too.
  add_executable(test_sha256_context_release tests/unit/test_sha256_context_release.c
    bootloader/src/bootloader_update.c bootloader/src/image_validate.c bootloader/src/metadata.c
    bootloader/src/crc32.c bootloader/src/storage.c bootloader/src/storage_mock.c
    bootloader/src/sha256_stm32_hal.c
    ${_launchcore_fake_hal}/fake_stm32_hal.c ${_launchcore_fake_hal}/fake_sw_sha256.c)
  target_include_directories(test_sha256_context_release PRIVATE bootloader/include ${_launchcore_fake_hal})
  target_compile_definitions(test_sha256_context_release PRIVATE
    LAUNCHCORE_STM32_HAL_HEADER="fake_stm32_hal.h" FAKE_HAL_NEW_API=0 LAUNCHCORE_STORAGE_MOCK_FALLBACK)
  add_test(NAME sha256_context_release COMMAND test_sha256_context_release)

  # Every validation path honours a failing SHA-256 backend and refuses
  # artifacts declaring the all-zero failure digest. The test supplies its own
  # backend, so the core sources are listed without sha256.c.
  add_executable(test_sha256_fail_closed tests/unit/test_sha256_fail_closed.c
    bootloader/src/app_install.c bootloader/src/boot_select.c bootloader/src/bootloader_update.c
    bootloader/src/bundle.c bootloader/src/delta.c bootloader/src/crc32.c bootloader/src/hmac_sha256.c
    bootloader/src/image_validate.c bootloader/src/metadata.c bootloader/src/recovery_install.c
    bootloader/src/storage.c bootloader/src/storage_mock.c
    update_lib/src/update_begin.c update_lib/src/update_write.c update_lib/src/update_finish.c
    update_lib/src/update_abort.c update_lib/src/bundle_update.c)
  target_include_directories(test_sha256_fail_closed PRIVATE bootloader/include update_lib/include)
  target_compile_definitions(test_sha256_fail_closed PRIVATE LAUNCHCORE_STORAGE_MOCK_FALLBACK)
  add_test(NAME sha256_fail_closed COMMAND test_sha256_fail_closed)

  add_executable(test_hmac_sha256 tests/unit/test_hmac_sha256.c)
  target_link_libraries(test_hmac_sha256 PRIVATE launchcore_core)
  add_test(NAME hmac_sha256 COMMAND test_hmac_sha256)

  # bootloader_signature_hmac.c enabled (accepts a valid HMAC only) and at its
  # default (fail-closed even for a valid HMAC).
  foreach(_variant enabled default)
    set(_target test_bootloader_signature_hmac_${_variant})
    add_executable(${_target} tests/unit/test_bootloader_signature_hmac.c
      ${LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC_SOURCE})
    target_link_libraries(${_target} PRIVATE launchcore_core)
    if(_variant STREQUAL "enabled")
      target_compile_definitions(${_target} PRIVATE LAUNCHCORE_BOOTLOADER_SIGNATURE_HMAC=1)
    endif()
    add_test(NAME bootloader_signature_hmac_${_variant} COMMAND ${_target})
  endforeach()

  add_executable(hmac_verify_cli tests/fixtures/hmac_verify_cli.c)
  target_link_libraries(hmac_verify_cli PRIVATE launchcore_core)
  add_test(NAME sign_bootloader_crosscheck
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/host/test_sign_bootloader.py"
            "$<TARGET_FILE:hmac_verify_cli>")
  # Writer and reader compiled into the test, with the board hook enabled.
  add_executable(test_boot_info tests/unit/test_boot_info.c
    bootloader/src/boot_info.c update_lib/src/boot_info_read.c)
  target_compile_definitions(test_boot_info PRIVATE LAUNCHCORE_BOOT_INFO_PLATFORM_HOOK=1)
  target_link_libraries(test_boot_info PRIVATE launchcore_update_lib)
  add_test(NAME boot_info COMMAND test_boot_info)
  # Optional XIP flash writer (not part of launchcore_update_lib: boards list
  # it explicitly). The test includes the source with fake device hooks.
  add_executable(test_xip_flash_writer tests/unit/test_xip_flash_writer.c)
  target_include_directories(test_xip_flash_writer PRIVATE update_lib/include bootloader/include)
  add_test(NAME xip_flash_writer COMMAND test_xip_flash_writer)
  # Optional drivers (bootloader/drivers): portable logic against fakes.
  add_executable(test_hyperbus tests/unit/test_hyperbus.c
    bootloader/drivers/hyperbus/hyperbus_flash.c
    bootloader/drivers/hyperbus/hyperbus_ram.c
    bootloader/drivers/hyperbus/hyperflash_storage.c)
  target_include_directories(test_hyperbus PRIVATE bootloader/include)
  add_test(NAME hyperbus COMMAND test_hyperbus)

  add_executable(test_stm32h7_flash tests/unit/test_stm32h7_flash.c
    bootloader/drivers/stm32h7/stm32h7_flash_storage.c)
  target_include_directories(test_stm32h7_flash PRIVATE bootloader/include)
  add_test(NAME stm32h7_flash COMMAND test_stm32h7_flash)

  add_executable(test_selfupdate tests/unit/test_selfupdate.c
    bootloader/drivers/common/selfupdate.c bootloader/src/crc32.c)
  target_include_directories(test_selfupdate PRIVATE bootloader/include)
  add_test(NAME selfupdate COMMAND test_selfupdate)

  add_executable(test_cortex_m_helpers tests/unit/test_cortex_m_helpers.c
    bootloader/drivers/cortex_m/dwt_tick.c bootloader/drivers/cortex_m/cortex_m7_cache.c)
  target_include_directories(test_cortex_m_helpers PRIVATE bootloader/include)
  add_test(NAME cortex_m_helpers COMMAND test_cortex_m_helpers)

  # Unit assertions contain executable test operations. Release's NDEBUG must
  # never turn those checks/calls into a successful no-op. Keep production
  # libraries and example/firmware targets on their original profile flags.
  set(_launchcore_assertion_tests
      test_image_header test_metadata test_slot_select test_streamed_update test_ab_slot_safety
      test_storage_dispatch test_legacy_storage_dispatch test_streamed_bootloader_update
      test_persist test_persist_strict test_persist_strict_write test_recovery
      test_single_slot_install test_delta_update test_storage_route test_storage_lazy_erase
      test_storage_route_h7 test_recovery_lcrp test_recovery_override test_sha256_stm32_hal_legacy
      test_sha256_stm32_hal_current test_sha256_stm32_hal_board_lock test_sha256_context_release
      test_hmac_sha256 test_bootloader_signature_hmac_enabled test_bootloader_signature_hmac_default
      test_boot_info test_xip_flash_writer test_persist_strict_repair test_persist_flash_word
      test_hyperbus test_stm32h7_flash test_selfupdate test_cortex_m_helpers test_sha256_fail_closed)
  foreach(_launchcore_test IN LISTS _launchcore_assertion_tests)
    if(MSVC)
      target_compile_options(${_launchcore_test} PRIVATE /UNDEBUG)
    elseif(CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
      target_compile_options(${_launchcore_test} PRIVATE -UNDEBUG)
    else()
      message(FATAL_ERROR
          "Unit tests require an assertion-enabled compiler configuration: "
          "add the compiler's test-target-only NDEBUG undefine option")
    endif()
  endforeach()
endif()
