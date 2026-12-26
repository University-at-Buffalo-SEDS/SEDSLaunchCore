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
# auto (default): the HASH peripheral when the part has one and the HAL is
# given (firmware builds), software otherwise.
set(LAUNCHCORE_SHA256_BACKEND "auto" CACHE STRING "SHA-256 implementation: auto, software or stm32_hal")
set_property(CACHE LAUNCHCORE_SHA256_BACKEND PROPERTY STRINGS auto software stm32_hal)
set(LAUNCHCORE_STM32_HAL_INCLUDE_DIRS "" CACHE STRING "STM32 HAL/CMSIS include directories for LAUNCHCORE_SHA256_BACKEND=stm32_hal")
set(LAUNCHCORE_STM32_HAL_SOURCES "" CACHE STRING "STM32 HAL sources (HASH driver and its dependencies) for LAUNCHCORE_SHA256_BACKEND=stm32_hal")
set(LAUNCHCORE_STM32_HAL_DEFINITIONS "" CACHE STRING "Compile definitions for the STM32 HAL, e.g. STM32H563xx;USE_HAL_DRIVER")
set(LAUNCHCORE_STM32_CMSIS_INCLUDE_DIRS "" CACHE STRING
    "CMSIS device and core include directories (hardware CRC-32; the HAL directories serve as well)")
set(LAUNCHCORE_STM32_DEVICE "" CACHE STRING "CMSIS part macro for hardware selection, e.g. STM32H735xx")
set(LAUNCHCORE_STM32_FAMILY "" CACHE STRING
    "STM32 family whose device header (stm32<family>xx.h) is checked, e.g. STM32H7; default from LAUNCHCORE_BOARD")
set(_launchcore_family "${LAUNCHCORE_STM32_FAMILY}")
if(_launchcore_family STREQUAL "")
  string(REGEX MATCH "^stm32[a-z][0-9]" _launchcore_family "${LAUNCHCORE_BOARD}")
endif()
string(TOUPPER "${_launchcore_family}" _launchcore_family)
set(_launchcore_stm32_definitions ${LAUNCHCORE_STM32_DEVICE} ${LAUNCHCORE_STM32_HAL_DEFINITIONS})
set(_launchcore_cmsis_include_dirs ${LAUNCHCORE_STM32_CMSIS_INCLUDE_DIRS} ${LAUNCHCORE_STM32_HAL_INCLUDE_DIRS})
# The stm32h7_external_basic template's own CMSIS options count as well.
if(LAUNCHCORE_STM32H7_CMSIS_INCLUDE_DIRS)
  list(APPEND _launchcore_cmsis_include_dirs ${LAUNCHCORE_STM32H7_CMSIS_INCLUDE_DIRS})
  if(NOT LAUNCHCORE_STM32_DEVICE AND NOT LAUNCHCORE_STM32_HAL_DEFINITIONS)
    if(DEFINED LAUNCHCORE_STM32H7_DEVICE)
      list(APPEND _launchcore_stm32_definitions ${LAUNCHCORE_STM32H7_DEVICE})
    else()
      list(APPEND _launchcore_stm32_definitions STM32H735xx)
    endif()
  endif()
endif()
list(REMOVE_DUPLICATES _launchcore_stm32_definitions)
set(_launchcore_sha256_backend "${LAUNCHCORE_SHA256_BACKEND}")
if(_launchcore_sha256_backend STREQUAL "auto")
  if(CMAKE_SYSTEM_NAME STREQUAL "Generic")
    launchcore_select_sha256_backend(OUT _launchcore_sha256_backend FAMILY "${_launchcore_family}"
      INCLUDE_DIRS ${LAUNCHCORE_STM32_HAL_INCLUDE_DIRS} DEFINITIONS ${_launchcore_stm32_definitions}
      SOURCES ${LAUNCHCORE_STM32_HAL_SOURCES})
  else()
    set(_launchcore_sha256_backend software)
  endif()
endif()
if(_launchcore_sha256_backend STREQUAL "software")
  set(_launchcore_sha256_source ${LAUNCHCORE_SHA256_SOFTWARE_SOURCE})
elseif(_launchcore_sha256_backend STREQUAL "stm32_hal")
  if(NOT LAUNCHCORE_STM32_HAL_INCLUDE_DIRS)
    message(FATAL_ERROR "LAUNCHCORE_SHA256_BACKEND=stm32_hal requires LAUNCHCORE_STM32_HAL_INCLUDE_DIRS")
  endif()
  set(_launchcore_sha256_source ${LAUNCHCORE_SHA256_STM32_HAL_SOURCE} ${LAUNCHCORE_STM32_HAL_SOURCES})
else()
  message(FATAL_ERROR "LAUNCHCORE_SHA256_BACKEND must be auto, software or stm32_hal (got '${LAUNCHCORE_SHA256_BACKEND}')")
endif()

# CRC-32 (image, header, metadata, persistent store and LCRP checksums).
# stm32 uses the STM32 CRC unit (bootloader/src/crc32_stm32.c, register level:
# only the CMSIS device header is needed). auto (default): the CRC unit on
# firmware builds given the CMSIS (or HAL) include directories and the part
# macro, software otherwise.
set(LAUNCHCORE_CRC32_BACKEND "auto" CACHE STRING "CRC-32 implementation: auto, software or stm32")
set_property(CACHE LAUNCHCORE_CRC32_BACKEND PROPERTY STRINGS auto software stm32)
set(_launchcore_crc32_backend "${LAUNCHCORE_CRC32_BACKEND}")
if(_launchcore_crc32_backend STREQUAL "auto")
  if(CMAKE_SYSTEM_NAME STREQUAL "Generic")
    launchcore_select_crc32_backend(OUT _launchcore_crc32_backend FAMILY "${_launchcore_family}"
      INCLUDE_DIRS ${_launchcore_cmsis_include_dirs} DEFINITIONS ${_launchcore_stm32_definitions})
  else()
    set(_launchcore_crc32_backend software)
  endif()
endif()
if(_launchcore_crc32_backend STREQUAL "software")
  set(_launchcore_crc32_source ${LAUNCHCORE_CRC32_SOFTWARE_SOURCE})
elseif(_launchcore_crc32_backend STREQUAL "stm32")
  if(NOT _launchcore_cmsis_include_dirs)
    message(FATAL_ERROR "LAUNCHCORE_CRC32_BACKEND=stm32 requires LAUNCHCORE_STM32_CMSIS_INCLUDE_DIRS "
                        "(or LAUNCHCORE_STM32_HAL_INCLUDE_DIRS) and LAUNCHCORE_STM32_DEVICE")
  endif()
  set(_launchcore_crc32_source ${LAUNCHCORE_CRC32_STM32_SOURCE})
else()
  message(FATAL_ERROR "LAUNCHCORE_CRC32_BACKEND must be auto, software or stm32 (got '${LAUNCHCORE_CRC32_BACKEND}')")
endif()

# Signatures (docs/security_model.md). ON (default): the bootloader accepts
# only images, bundles and provisioning records signed by one of
# LAUNCHCORE_SIGNING_PUBLIC_KEYS (.pub files from tools/launchcore_keys.py
# public). OFF: a no-sign bench bootloader that checks no signatures.
# Host builds without keys trust the RFC 8032 test key (never on hardware).
option(LAUNCHCORE_SIGNING "Build a signing (Ed25519) bootloader; OFF builds a no-sign bench bootloader" ON)
set(LAUNCHCORE_SIGNING_PUBLIC_KEYS "" CACHE STRING
    "Ed25519 public key files (.pub) the bootloader trusts, newest first (semicolon separated)")
option(LAUNCHCORE_ALLOW_TEST_SIGNING_KEY
  "Let LAUNCHCORE_SIGNING_PUBLIC_KEYS name the public RFC 8032 test key (size checks only, never hardware)" OFF)
set(_launchcore_signing_keys ${LAUNCHCORE_SIGNING_PUBLIC_KEYS})
set(_launchcore_allow_test_key "")
if(LAUNCHCORE_ALLOW_TEST_SIGNING_KEY)
  set(_launchcore_allow_test_key ALLOW_TEST_KEY)
endif()
if(LAUNCHCORE_SIGNING AND NOT _launchcore_signing_keys)
  if(CMAKE_SYSTEM_NAME STREQUAL "Generic")
    message(FATAL_ERROR "LAUNCHCORE_SIGNING=ON needs LAUNCHCORE_SIGNING_PUBLIC_KEYS "
                        "(tools/launchcore_keys.py public), or -DLAUNCHCORE_SIGNING=OFF for a no-sign bench build")
  endif()
  set(_launchcore_signing_keys "${LAUNCHCORE_TEST_PUBLIC_KEY_FILE}")
  set(_launchcore_allow_test_key ALLOW_TEST_KEY)
endif()
if(NOT LAUNCHCORE_SIGNING)
  launchcore_report_no_sign("launchcore_bootloader.elf (${LAUNCHCORE_BOARD})")
endif()

# The reference builds here (BSP templates, example boards) are single
# bootloaders built without a board configuration file: they opt out of the
# two-copy default explicitly (config.h). Real boards choose in their own
# LAUNCHCORE_CONFIG_FILE.
if(CMAKE_SYSTEM_NAME STREQUAL "Generic")
  add_compile_definitions(LAUNCHCORE_BOOTLOADER_COPIES=0)
endif()

set(LAUNCHCORE_CORE_SOURCES
  bootloader/src/app_install.c
  bootloader/src/boot_info.c
  bootloader/src/boot_select.c
  bootloader/src/bootloader_update.c
  bootloader/src/bundle.c
  bootloader/src/delta.c
  ${_launchcore_crc32_source}
  bootloader/src/image_validate.c
  bootloader/src/metadata.c
  bootloader/src/persist.c
  bootloader/src/provision.c
  bootloader/src/provision_install.c
  bootloader/src/recovery.c
  bootloader/src/recovery_install.c
  bootloader/src/signing_auth.c
  bootloader/src/signing_policy.c
  ${_launchcore_sha256_source}
  bootloader/src/storage.c
  bootloader/src/thermal.c
)

# launchcore_core: the no-sign build of the core, used by the application
# library and the unit tests of everything signature-independent.
# launchcore_core_signed: the same sources with LAUNCHCORE_SIGNING=1 and the
# Ed25519 verifier; the program linking it supplies
# launchcore_signing_public_keys() (generated for the bootloader, a test
# table in the signature tests).
set(LAUNCHCORE_ED25519_BACKEND "monocypher" CACHE STRING
    "Ed25519 backend of the signing bootloader: monocypher (fast, ~11 KiB) or compact (~4 KiB, slower)")
set_property(CACHE LAUNCHCORE_ED25519_BACKEND PROPERTY STRINGS monocypher compact)

foreach(_launchcore_variant core core_signed core_signed_compact)
  add_library(launchcore_${_launchcore_variant} ${LAUNCHCORE_CORE_SOURCES})
  target_include_directories(launchcore_${_launchcore_variant} PUBLIC bootloader/include)
  if(_launchcore_sha256_backend STREQUAL "stm32_hal")
    target_include_directories(launchcore_${_launchcore_variant} PUBLIC ${LAUNCHCORE_STM32_HAL_INCLUDE_DIRS})
    target_compile_definitions(launchcore_${_launchcore_variant} PUBLIC ${LAUNCHCORE_STM32_HAL_DEFINITIONS})
  endif()
  if(_launchcore_crc32_backend STREQUAL "stm32")
    target_include_directories(launchcore_${_launchcore_variant} PRIVATE ${_launchcore_cmsis_include_dirs})
    target_compile_definitions(launchcore_${_launchcore_variant} PRIVATE ${_launchcore_stm32_definitions})
  endif()
  # Host builds keep the RAM mock as the default storage driver for tests and
  # examples. Firmware builds never link it: a board registers its own driver,
  # and unregistered storage fails with LAUNCHCORE_STORAGE_ERR_INIT.
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Generic")
    target_sources(launchcore_${_launchcore_variant} PRIVATE bootloader/src/storage_mock.c)
    target_compile_definitions(launchcore_${_launchcore_variant} PRIVATE LAUNCHCORE_STORAGE_MOCK_FALLBACK)
  endif()
endforeach()
target_compile_definitions(launchcore_core PUBLIC LAUNCHCORE_SIGNING=0)
launchcore_add_ed25519_backend(launchcore_core_signed monocypher)
target_include_directories(launchcore_core_signed PUBLIC "${LAUNCHCORE_MONOCYPHER_INCLUDE_DIR}")
target_compile_definitions(launchcore_core_signed PUBLIC LAUNCHCORE_SIGNING=1)
launchcore_add_ed25519_backend(launchcore_core_signed_compact compact)
target_compile_definitions(launchcore_core_signed_compact PUBLIC LAUNCHCORE_SIGNING=1)

set(LAUNCHCORE_UPDATE_LIB_SOURCES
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
add_library(launchcore_update_lib ${LAUNCHCORE_UPDATE_LIB_SOURCES})
target_include_directories(launchcore_update_lib PUBLIC update_lib/include bootloader/include)
target_link_libraries(launchcore_update_lib PUBLIC launchcore_core)

# The application library built for a signing bootloader (tests only here;
# boards compile update_lib with their own LAUNCHCORE_SIGNING).
add_library(launchcore_update_lib_signed ${LAUNCHCORE_UPDATE_LIB_SOURCES})
target_include_directories(launchcore_update_lib_signed PUBLIC update_lib/include bootloader/include)
target_link_libraries(launchcore_update_lib_signed PUBLIC launchcore_core_signed)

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
if(LAUNCHCORE_SIGNING)
  if(LAUNCHCORE_ED25519_BACKEND STREQUAL "compact")
    target_link_libraries(launchcore_bootloader.elf PRIVATE launchcore_core_signed_compact)
  else()
    target_link_libraries(launchcore_bootloader.elf PRIVATE launchcore_core_signed)
  endif()
  target_compile_definitions(launchcore_bootloader.elf PRIVATE LAUNCHCORE_SIGNING=1)
  launchcore_add_signing_public_keys(TARGET launchcore_bootloader.elf
    KEYS ${_launchcore_signing_keys} ${_launchcore_allow_test_key})
else()
  target_link_libraries(launchcore_bootloader.elf PRIVATE launchcore_core)
endif()

add_executable(example_app_external_xip.elf examples/app_external_xip/src/main.c)
target_include_directories(example_app_external_xip.elf PRIVATE update_lib/include)
target_link_libraries(example_app_external_xip.elf PRIVATE launchcore_update_lib)

add_executable(example_app_internal_slot.elf examples/app_internal_slot/src/main.c)
target_include_directories(example_app_internal_slot.elf PRIVATE update_lib/include)
target_link_libraries(example_app_internal_slot.elf PRIVATE launchcore_update_lib)

# An application for a signing bootloader links without the verifier or a key
# table (only the bootloader holds keys).
add_executable(example_app_signing_bootloader.elf examples/app_internal_slot/src/main.c)
target_include_directories(example_app_signing_bootloader.elf PRIVATE update_lib/include)
target_link_libraries(example_app_signing_bootloader.elf PRIVATE launchcore_update_lib_signed)

if(CMAKE_SYSTEM_NAME STREQUAL "Generic")
  foreach(arm_target
      launchcore_core
      launchcore_core_signed
      launchcore_core_signed_compact
      launchcore_update_lib
      launchcore_update_lib_signed
      launchcore_bootloader.elf
      example_app_external_xip.elf
      example_app_internal_slot.elf
      example_app_signing_bootloader.elf)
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
    bootloader/src/recovery.c bootloader/src/recovery_install.c bootloader/src/sha256.c
    bootloader/src/signing_auth.c bootloader/src/signing_policy.c)
  target_include_directories(test_legacy_storage_dispatch PRIVATE bootloader/include)
  target_compile_definitions(test_legacy_storage_dispatch PRIVATE LEGACY_DISPATCH LAUNCHCORE_SIGNING=0)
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

  add_executable(test_persist_reserve tests/unit/test_persist_reserve.c)
  target_link_libraries(test_persist_reserve PRIVATE launchcore_core)
  add_test(NAME persist_reserve COMMAND test_persist_reserve)

  # The strict writers' history check against its per-record reference form.
  add_executable(test_persist_history tests/unit/test_persist_history.c tests/unit/persist_history_reference.c)
  target_link_libraries(test_persist_history PRIVATE launchcore_core)
  add_test(NAME persist_history COMMAND test_persist_history)

  add_executable(test_persist_flash_word tests/unit/test_persist_flash_word.c)
  target_link_libraries(test_persist_flash_word PRIVATE launchcore_core)
  add_test(NAME persist_flash_word COMMAND test_persist_flash_word)

  add_executable(test_recovery tests/unit/test_recovery.c)
  target_link_libraries(test_recovery PRIVATE launchcore_core)
  add_test(NAME recovery COMMAND test_recovery)

  add_executable(test_single_slot_install tests/unit/test_single_slot_install.c)
  target_link_libraries(test_single_slot_install PRIVATE launchcore_update_lib)
  add_test(NAME single_slot_install COMMAND test_single_slot_install)

  # Bundles on an A/B layout without an application staging area. Own copy of
  # bundle_update.c: the boot-info block names the running bootloader.
  add_executable(test_bundle_split tests/unit/test_bundle_split.c
    update_lib/src/bundle_update.c bootloader/src/boot_info.c)
  target_compile_definitions(test_bundle_split PRIVATE LAUNCHCORE_BOOT_INFO_ENABLE=1)
  target_link_libraries(test_bundle_split PRIVATE launchcore_update_lib)
  add_test(NAME bundle_split COMMAND test_bundle_split)

  # Two bootloader copies: the real first stage and update code on a simulated
  # board, once per chip family (watchdog, flash word, how a torn word reads).
  # Own copies of the sources that depend on LAUNCHCORE_BOOTLOADER_COPIES.
  foreach(_chip STM32H7 STM32G4 STM32H5 STM32U5 STM32L5)
    string(TOLOWER "${_chip}" _chip_lower)
    set(_t test_bootloader_copies_${_chip_lower})
    add_executable(${_t} tests/unit/test_bootloader_copies.c
      bootloader/first_stage/first_stage.c
      bootloader/src/bootloader_copies.c bootloader/src/bundle.c bootloader/src/bootloader_update.c
      bootloader/src/boot_info.c update_lib/src/bundle_update.c update_lib/src/confirm_boot.c
      update_lib/src/boot_info_read.c)
    target_include_directories(${_t} PRIVATE tests/fixtures bootloader/first_stage)
    target_compile_definitions(${_t} PRIVATE
      "LAUNCHCORE_CONFIG_FILE=\"copies_config.h\"" FIRST_STAGE_HOST_TEST FIRST_STAGE_CHIP_${_chip}
      FIRST_STAGE_COPY_A=0x20000u FIRST_STAGE_COPY_B=0x22000u FIRST_STAGE_COPY_SIZE=0x2000u
      FIRST_STAGE_RAM_BASE=0x24000000u FIRST_STAGE_HANDOFF=0xF0000000u FIRST_STAGE_STACK=0xF0001000u)
    target_link_libraries(${_t} PRIVATE launchcore_update_lib)
    add_test(NAME bootloader_copies_${_chip_lower} COMMAND ${_t})
  endforeach()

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
  # The same with thermal protection: LCRP holds the governor's pauses off.
  add_executable(test_recovery_lcrp_thermal tests/unit/test_recovery_lcrp.c
    bootloader/src/recovery_lcrp.c bootloader/src/recovery.c)
  target_link_libraries(test_recovery_lcrp_thermal PRIVATE launchcore_core)
  target_compile_definitions(test_recovery_lcrp_thermal PRIVATE LAUNCHCORE_RECOVERY_LCRP=1 LAUNCHCORE_THERMAL=1)
  add_test(NAME recovery_lcrp_thermal
    COMMAND test_recovery_lcrp_thermal "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/lcrp_golden.txt")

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

  # STM32 CRC-unit CRC-32 against a register-level model of the unit, with
  # the clock bit of the G4/H5/U5 (AHB1ENR) and of the H7 (AHB4ENR).
  set(_launchcore_fake_crc tests/fixtures/fake_stm32_crc)
  foreach(_variant ahb1 h7)
    set(_target test_crc32_stm32_${_variant})
    add_executable(${_target} tests/unit/test_crc32_stm32.c bootloader/src/crc32_stm32.c
      ${_launchcore_fake_crc}/stm32_crc_mock.c)
    target_include_directories(${_target} PRIVATE bootloader/include ${_launchcore_fake_crc})
    target_compile_definitions(${_target} PRIVATE LAUNCHCORE_STM32_DEVICE_HEADER="stm32_crc_mock.h")
    if(_variant STREQUAL "h7")
      target_compile_definitions(${_target} PRIVATE FAKE_CRC_H7=1)
    endif()
    add_test(NAME crc32_stm32_${_variant} COMMAND ${_target})
  endforeach()
  # The signing, boot, install and LCRP paths with every CRC-32 on the
  # modelled unit: core libraries built with crc32_stm32.c.
  set(_launchcore_hwcrc_core_sources ${LAUNCHCORE_CORE_SOURCES})
  list(REMOVE_ITEM _launchcore_hwcrc_core_sources ${_launchcore_crc32_source})
  foreach(_variant core_hwcrc core_signed_hwcrc)
    add_library(launchcore_${_variant} STATIC ${_launchcore_hwcrc_core_sources} bootloader/src/storage_mock.c
      bootloader/src/crc32_stm32.c ${_launchcore_fake_crc}/stm32_crc_mock.c)
    target_include_directories(launchcore_${_variant} PUBLIC bootloader/include ${_launchcore_fake_crc})
    target_compile_definitions(launchcore_${_variant} PRIVATE
      LAUNCHCORE_STM32_DEVICE_HEADER="stm32_crc_mock.h" LAUNCHCORE_STORAGE_MOCK_FALLBACK)
  endforeach()
  target_compile_definitions(launchcore_core_hwcrc PUBLIC LAUNCHCORE_SIGNING=0)
  launchcore_add_ed25519_backend(launchcore_core_signed_hwcrc monocypher)
  target_include_directories(launchcore_core_signed_hwcrc PUBLIC "${LAUNCHCORE_MONOCYPHER_INCLUDE_DIR}")
  target_compile_definitions(launchcore_core_signed_hwcrc PUBLIC LAUNCHCORE_SIGNING=1)
  add_library(launchcore_update_lib_signed_hwcrc STATIC ${LAUNCHCORE_UPDATE_LIB_SOURCES})
  target_include_directories(launchcore_update_lib_signed_hwcrc PUBLIC update_lib/include bootloader/include)
  target_link_libraries(launchcore_update_lib_signed_hwcrc PUBLIC launchcore_core_signed_hwcrc)
  add_executable(test_signing_hwcrc tests/unit/test_signing.c tests/fixtures/bootloader_main.c)
  target_compile_definitions(test_signing_hwcrc PRIVATE LAUNCHCORE_TEST_HWCRC=1)
  target_link_libraries(test_signing_hwcrc PRIVATE launchcore_update_lib_signed_hwcrc)
  add_test(NAME signing_hwcrc COMMAND test_signing_hwcrc)
  # LCRP against the golden exchanges (CRCs from Python's zlib).
  add_executable(test_recovery_lcrp_hwcrc tests/unit/test_recovery_lcrp.c
    bootloader/src/recovery_lcrp.c bootloader/src/recovery.c)
  target_link_libraries(test_recovery_lcrp_hwcrc PRIVATE launchcore_core_hwcrc)
  target_compile_definitions(test_recovery_lcrp_hwcrc PRIVATE LAUNCHCORE_RECOVERY_LCRP=1)
  add_test(NAME recovery_lcrp_hwcrc
    COMMAND test_recovery_lcrp_hwcrc "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/lcrp_golden.txt")

  # Core callers always finish a SHA-256 context, so the hardware backend's
  # lock is released on storage errors and CRC mismatches too.
  add_executable(test_sha256_context_release tests/unit/test_sha256_context_release.c
    bootloader/src/bootloader_update.c bootloader/src/image_validate.c bootloader/src/metadata.c
    bootloader/src/crc32.c bootloader/src/storage.c bootloader/src/storage_mock.c
    bootloader/src/sha256_stm32_hal.c bootloader/src/signing_auth.c bootloader/src/signing_policy.c
    ${_launchcore_fake_hal}/fake_stm32_hal.c ${_launchcore_fake_hal}/fake_sw_sha256.c)
  target_include_directories(test_sha256_context_release PRIVATE bootloader/include ${_launchcore_fake_hal})
  target_compile_definitions(test_sha256_context_release PRIVATE
    LAUNCHCORE_STM32_HAL_HEADER="fake_stm32_hal.h" FAKE_HAL_NEW_API=0 LAUNCHCORE_STORAGE_MOCK_FALLBACK
    LAUNCHCORE_SIGNING=0)
  add_test(NAME sha256_context_release COMMAND test_sha256_context_release)

  # Every validation path honours a failing SHA-256 backend and refuses
  # artifacts declaring the all-zero failure digest. The test supplies its own
  # backend, so the core sources are listed without sha256.c.
  add_executable(test_sha256_fail_closed tests/unit/test_sha256_fail_closed.c
    bootloader/src/app_install.c bootloader/src/boot_select.c bootloader/src/bootloader_update.c
    bootloader/src/bundle.c bootloader/src/delta.c bootloader/src/crc32.c bootloader/src/signing_auth.c
    bootloader/src/signing_policy.c
    bootloader/src/image_validate.c bootloader/src/metadata.c bootloader/src/recovery_install.c
    bootloader/src/storage.c bootloader/src/storage_mock.c
    update_lib/src/update_begin.c update_lib/src/update_write.c update_lib/src/update_finish.c
    update_lib/src/update_abort.c update_lib/src/bundle_update.c)
  target_include_directories(test_sha256_fail_closed PRIVATE bootloader/include update_lib/include)
  target_compile_definitions(test_sha256_fail_closed PRIVATE LAUNCHCORE_STORAGE_MOCK_FALLBACK LAUNCHCORE_SIGNING=0)
  add_test(NAME sha256_fail_closed COMMAND test_sha256_fail_closed)

  # Ed25519 (RFC 8032 vectors) and the signing policy on every install and
  # boot path, against launchcore_core_signed with a test key table.
  add_executable(test_ed25519 tests/unit/test_ed25519.c)
  target_link_libraries(test_ed25519 PRIVATE launchcore_core_signed)
  add_test(NAME ed25519 COMMAND test_ed25519)
  # The compact backend against the same vectors, and against Monocypher's
  # signer on many generated and corrupted signatures.
  add_executable(test_ed25519_compact tests/unit/test_ed25519.c
    third_party/monocypher/monocypher.c third_party/monocypher/monocypher-ed25519.c)
  target_include_directories(test_ed25519_compact PRIVATE "${LAUNCHCORE_MONOCYPHER_INCLUDE_DIR}")
  target_compile_definitions(test_ed25519_compact PRIVATE LAUNCHCORE_TEST_COMPACT_BACKEND=1)
  target_link_libraries(test_ed25519_compact PRIVATE launchcore_core_signed_compact)
  add_test(NAME ed25519_compact COMMAND test_ed25519_compact)

  add_executable(test_signing tests/unit/test_signing.c tests/fixtures/bootloader_main.c)
  target_link_libraries(test_signing PRIVATE launchcore_update_lib_signed)
  add_test(NAME signing COMMAND test_signing)
  add_executable(test_signing_compact tests/unit/test_signing.c tests/fixtures/bootloader_main.c
    third_party/monocypher/monocypher.c third_party/monocypher/monocypher-ed25519.c)
  target_include_directories(test_signing_compact PRIVATE "${LAUNCHCORE_MONOCYPHER_INCLUDE_DIR}")
  target_link_libraries(test_signing_compact PRIVATE launchcore_core_signed_compact)
  add_test(NAME signing_compact COMMAND test_signing_compact)

  # Adoption of a factory/SWD-flashed Slot A image over existing metadata, on
  # the real boot flow, for a signing and a no-sign bootloader.
  add_executable(test_boot_adopt_signed tests/unit/test_boot_adopt.c tests/fixtures/bootloader_main.c)
  target_link_libraries(test_boot_adopt_signed PRIVATE launchcore_update_lib_signed)
  add_test(NAME boot_adopt_signed COMMAND test_boot_adopt_signed)
  add_executable(test_boot_adopt_nosign tests/unit/test_boot_adopt.c tests/fixtures/bootloader_main.c)
  target_link_libraries(test_boot_adopt_nosign PRIVATE launchcore_update_lib)
  add_test(NAME boot_adopt_nosign COMMAND test_boot_adopt_nosign)

  # A flash ECC double error in a bootloader read (torn metadata, trial
  # counter, pending or staged image) is damage, never a hang, on the real boot
  # flow, once per family whose double error raises an NMI (registers from
  # launchcore/flash_ecc_chips.h, accesses modelled by the test).
  foreach(_part STM32G491xx STM32U585xx STM32L552xx STM32H523xx)
    string(TOLOWER ${_part} _part_lower)
    set(_t test_boot_ecc_${_part_lower})
    add_executable(${_t} tests/unit/test_boot_ecc.c tests/fixtures/bootloader_main.c)
    target_include_directories(${_t} PRIVATE tests/fixtures)
    target_compile_definitions(${_t} PRIVATE ${_part} LAUNCHCORE_TEST_CHIP="${_part}"
      "LAUNCHCORE_CONFIG_FILE=\"boot_ecc_config.h\"")
    target_link_libraries(${_t} PRIVATE launchcore_update_lib_signed)
    add_test(NAME boot_ecc_${_part_lower} COMMAND ${_t})
  endforeach()

  # Provisioning records on both builds.
  add_executable(test_provision_nosign tests/unit/test_provision.c)
  target_link_libraries(test_provision_nosign PRIVATE launchcore_core)
  add_test(NAME provision_nosign COMMAND test_provision_nosign)
  add_executable(test_provision_signing tests/unit/test_provision.c)
  target_link_libraries(test_provision_signing PRIVATE launchcore_core_signed)
  add_test(NAME provision_signing COMMAND test_provision_signing)

  # Bootloader flashing of an external-flash board (H7 route table): LCRP
  # revision 2, Ed25519 over the HyperFlash slot, provisioning to internal flash.
  add_executable(test_lcrp_external_flash tests/unit/test_lcrp_external_flash.c
    bootloader/src/recovery_lcrp.c bootloader/src/storage_route.c)
  target_compile_definitions(test_lcrp_external_flash PRIVATE LAUNCHCORE_LCRP_WRITE_ALIGN=16u)
  target_link_libraries(test_lcrp_external_flash PRIVATE launchcore_core_signed)
  add_test(NAME lcrp_external_flash COMMAND test_lcrp_external_flash)

  # The no-sign policy: unsigned accepted, signed refused everywhere.
  add_executable(test_signing_nosign tests/unit/test_signing_nosign.c)
  target_link_libraries(test_signing_nosign PRIVATE launchcore_update_lib)
  add_test(NAME signing_nosign COMMAND test_signing_nosign)

  # tools/launchcore_sign.py output checked by the C verifier.
  add_executable(signing_verify_cli tests/fixtures/signing_verify_cli.c)
  target_link_libraries(signing_verify_cli PRIVATE launchcore_core_signed)
  add_test(NAME signing_tools_crosscheck
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/host/signing_crosscheck.py"
            "$<TARGET_FILE:signing_verify_cli>")
  set_tests_properties(signing_tools_crosscheck PROPERTIES SKIP_RETURN_CODE 77)
  # Writer and reader compiled into the test, with the board hook enabled.
  add_executable(test_boot_info tests/unit/test_boot_info.c
    bootloader/src/boot_info.c update_lib/src/boot_info_read.c)
  target_compile_definitions(test_boot_info PRIVATE LAUNCHCORE_BOOT_INFO_PLATFORM_HOOK=1
    LAUNCHCORE_BOOT_INFO_THERMAL_FIELDS=1)
  target_link_libraries(test_boot_info PRIVATE launchcore_update_lib)
  add_test(NAME boot_info COMMAND test_boot_info)
  # A board without thermal fields and a 96-byte reservation: the 1.0 block.
  add_executable(test_boot_info_v1_0 tests/unit/test_boot_info_v1_0.c
    bootloader/src/boot_info.c update_lib/src/boot_info_read.c)
  target_compile_definitions(test_boot_info_v1_0 PRIVATE LAUNCHCORE_BOOT_INFO_REGION_SIZE=96u)
  target_link_libraries(test_boot_info_v1_0 PRIVATE launchcore_update_lib)
  add_test(NAME boot_info_v1_0 COMMAND test_boot_info_v1_0)

  add_executable(test_thermal tests/unit/test_thermal.c
    bootloader/src/thermal.c bootloader/src/thermal_boot.c bootloader/drivers/stm32h7/stm32h7_thermal.c)
  target_include_directories(test_thermal PRIVATE bootloader/include)
  target_compile_definitions(test_thermal PRIVATE LAUNCHCORE_THERMAL=1 LAUNCHCORE_THERMAL_POWER_DOWN=1)
  add_test(NAME thermal COMMAND test_thermal)
  add_executable(test_thermal_no_power_down tests/unit/test_thermal.c
    bootloader/src/thermal.c bootloader/src/thermal_boot.c bootloader/drivers/stm32h7/stm32h7_thermal.c)
  target_include_directories(test_thermal_no_power_down PRIVATE bootloader/include)
  target_compile_definitions(test_thermal_no_power_down PRIVATE LAUNCHCORE_THERMAL=1 LAUNCHCORE_THERMAL_POWER_DOWN=0)
  add_test(NAME thermal_no_power_down COMMAND test_thermal_no_power_down)
  # The STM32G4 driver's pure part, and the hook as the G4 boards set it up.
  add_executable(test_stm32g4_thermal tests/unit/test_stm32g4_thermal.c
    bootloader/src/thermal.c bootloader/src/thermal_boot.c bootloader/drivers/stm32g4/stm32g4_thermal.c)
  target_include_directories(test_stm32g4_thermal PRIVATE bootloader/include)
  target_compile_definitions(test_stm32g4_thermal PRIVATE LAUNCHCORE_THERMAL=1
    LAUNCHCORE_THERMAL_POWER_DOWN=1 LAUNCHCORE_THERMAL_CLOCK_STEPS=1u)
  add_test(NAME stm32g4_thermal COMMAND test_stm32g4_thermal)
  # Optional XIP flash writer (not part of launchcore_update_lib: boards list
  # it explicitly). The test includes the source with fake device hooks.
  add_executable(test_xip_flash_writer tests/unit/test_xip_flash_writer.c)
  target_include_directories(test_xip_flash_writer PRIVATE update_lib/include bootloader/include)
  add_test(NAME xip_flash_writer COMMAND test_xip_flash_writer)
  add_executable(test_fast_flash tests/unit/test_fast_flash.c update_lib/src/fast_flash.c)
  target_include_directories(test_fast_flash PRIVATE update_lib/include bootloader/include)
  add_test(NAME fast_flash COMMAND test_fast_flash)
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
      test_single_slot_install test_bundle_split test_delta_update test_storage_route test_storage_lazy_erase
      test_storage_route_h7 test_recovery_lcrp test_recovery_lcrp_thermal test_recovery_override test_sha256_stm32_hal_legacy
      test_sha256_stm32_hal_current test_sha256_stm32_hal_board_lock test_sha256_context_release
      test_ed25519 test_ed25519_compact test_signing test_signing_compact test_signing_nosign test_provision_nosign test_provision_signing
      test_lcrp_external_flash test_thermal test_thermal_no_power_down test_stm32g4_thermal
      test_boot_info test_boot_info_v1_0 test_xip_flash_writer test_fast_flash test_persist_strict_repair test_persist_reserve test_persist_history test_persist_flash_word
      test_hyperbus test_stm32h7_flash test_selfupdate test_cortex_m_helpers test_sha256_fail_closed
      test_crc32_stm32_ahb1 test_crc32_stm32_h7 test_signing_hwcrc test_recovery_lcrp_hwcrc)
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
