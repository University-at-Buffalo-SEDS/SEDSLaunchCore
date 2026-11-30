# Helpers for execute-in-place applications that program their own flash
# (docs/xip_applications.md).
#
#   launchcore_add_xip_flash_writer(<target> [CORTEXM] [HYPERBUS])
#     Adds update_lib/src/xip_flash_writer.c to <target>, plus the Cortex-M
#     platform hooks (CORTEXM) and the hb_flash_* HyperBus device binding
#     (HYPERBUS), compiled with -fno-builtin -fno-tree-loop-distribute-patterns
#     so GCC never turns a RAM-resident loop into a libc call.

get_filename_component(_LAUNCHCORE_XIP_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

function(launchcore_add_xip_flash_writer target)
  cmake_parse_arguments(ARG "CORTEXM;HYPERBUS" "" "" ${ARGN})
  set(_src "${_LAUNCHCORE_XIP_ROOT}/update_lib/src")
  set(_sources "${_src}/xip_flash_writer.c")
  if(ARG_CORTEXM)
    list(APPEND _sources "${_src}/xip_flash_writer_cortexm.c")
  endif()
  if(ARG_HYPERBUS)
    list(APPEND _sources "${_src}/xip_flash_hyperbus.c")
  endif()
  target_sources(${target} PRIVATE ${_sources})
  target_include_directories(${target} PRIVATE
    "${_LAUNCHCORE_XIP_ROOT}/update_lib/include"
    "${_LAUNCHCORE_XIP_ROOT}/bootloader/include")
  set_source_files_properties(${_sources} TARGET_DIRECTORY ${target}
    PROPERTIES COMPILE_OPTIONS "-fno-builtin;-fno-tree-loop-distribute-patterns")
endfunction()
