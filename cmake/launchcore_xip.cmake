# Helpers for execute-in-place applications that program their own flash
# (docs/xip_applications.md).
#
#   launchcore_add_xip_flash_writer(<target> [CORTEXM] [HYPERBUS])
#     Adds update_lib/src/xip_flash_writer.c to <target>, plus the Cortex-M
#     platform hooks (CORTEXM) and the hb_flash_* HyperBus device binding
#     (HYPERBUS), compiled with -fno-builtin -fno-tree-loop-distribute-patterns
#     so GCC never turns a RAM-resident loop into a libc call.
#
#   launchcore_add_system_xip(<target>)
#     Adds update_lib/src/system_xip.c (SystemInit for XIP applications), which
#     also loads the fast functions of launchcore/fast.h, and
#     update_lib/src/fast_flash.c.
#
#   launchcore_check_section_isolation(<target>
#       SECTIONS <section>... [FORBID <lo-hi>...] [SELF_CONTAINED]
#       [REQUIRE_SYMBOLS <name>...] [ALLOW_SYMBOLS <name>...]
#       [ALLOW_LITERALS <value|lo-hi>...] [ALLOW_REGISTER_BRANCHES]
#       [OBJDUMP <path>])
#     Post-link step running tools/check_section_isolation.py on <target>;
#     the build fails if a checked section can reach a forbidden range.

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

function(launchcore_add_system_xip target)
  target_sources(${target} PRIVATE
    "${_LAUNCHCORE_XIP_ROOT}/update_lib/src/system_xip.c"
    "${_LAUNCHCORE_XIP_ROOT}/update_lib/src/fast_flash.c")
  target_include_directories(${target} PRIVATE
    "${_LAUNCHCORE_XIP_ROOT}/update_lib/include"
    "${_LAUNCHCORE_XIP_ROOT}/bootloader/include")
endfunction()

function(launchcore_check_section_isolation target)
  cmake_parse_arguments(ARG "SELF_CONTAINED;ALLOW_REGISTER_BRANCHES" "OBJDUMP"
                        "SECTIONS;FORBID;REQUIRE_SYMBOLS;ALLOW_SYMBOLS;ALLOW_LITERALS" ${ARGN})
  if(NOT ARG_SECTIONS)
    message(FATAL_ERROR "launchcore_check_section_isolation(${target}): SECTIONS is required")
  endif()
  if(NOT ARG_FORBID AND NOT ARG_SELF_CONTAINED)
    message(FATAL_ERROR "launchcore_check_section_isolation(${target}): give FORBID or SELF_CONTAINED")
  endif()
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  set(_objdump "${ARG_OBJDUMP}")
  if(NOT _objdump)
    if(CMAKE_OBJDUMP)
      set(_objdump "${CMAKE_OBJDUMP}")
    else()
      set(_objdump arm-none-eabi-objdump)
    endif()
  endif()
  set(_args --objdump "${_objdump}")
  foreach(_s IN LISTS ARG_SECTIONS)
    list(APPEND _args --section "${_s}")
  endforeach()
  foreach(_r IN LISTS ARG_FORBID)
    list(APPEND _args --forbid "${_r}")
  endforeach()
  foreach(_n IN LISTS ARG_REQUIRE_SYMBOLS)
    list(APPEND _args --require-symbol "${_n}")
  endforeach()
  foreach(_n IN LISTS ARG_ALLOW_SYMBOLS)
    list(APPEND _args --allow-symbol "${_n}")
  endforeach()
  foreach(_v IN LISTS ARG_ALLOW_LITERALS)
    list(APPEND _args --allow-literal "${_v}")
  endforeach()
  if(ARG_SELF_CONTAINED)
    list(APPEND _args --self-contained)
  endif()
  if(ARG_ALLOW_REGISTER_BRANCHES)
    list(APPEND _args --allow-register-branches)
  endif()
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND "${Python3_EXECUTABLE}" "${_LAUNCHCORE_XIP_ROOT}/tools/check_section_isolation.py"
            "$<TARGET_FILE:${target}>" ${_args}
    COMMENT "Checking ${ARG_SECTIONS} isolation in ${target}"
    VERBATIM)
endfunction()
