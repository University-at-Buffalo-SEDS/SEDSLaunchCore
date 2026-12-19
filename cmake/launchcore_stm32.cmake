function(launchcore_get_stm32_cpu out_var board_name)
  string(TOLOWER "${board_name}" board_lower)

  if(board_lower MATCHES "^stm32g4")
    set(cpu "cortex-m4")
  elseif(board_lower MATCHES "^stm32h5")
    set(cpu "cortex-m33")
  elseif(board_lower MATCHES "^stm32h7")
    set(cpu "cortex-m7")
  elseif(board_lower MATCHES "^stm32u7")
    set(cpu "cortex-m33")
  else()
    set(cpu "${LAUNCHCORE_CPU}")
  endif()

  if(cpu STREQUAL "")
    message(FATAL_ERROR "Unable to infer ARM CPU for LAUNCHCORE_BOARD='${board_name}'. Set -DLAUNCHCORE_CPU=<cortex-m...>.")
  endif()

  set(${out_var} "${cpu}" PARENT_SCOPE)
endfunction()

# Default LaunchCore image header size for a core, which is also the vector
# table's offset inside a slot. VTOR needs the table aligned to its size
# rounded up to a power of two, so a table of up to 128 entries fits 0x200 and
# one of 129-256 entries needs 0x400. STM32G4 (Cortex-M4, at most 118 entries)
# keeps 0x200. STM32H7 (Cortex-M7, 166 entries), STM32H5 (Cortex-M33, H523:
# 149 entries) and STM32U5 (Cortex-M33, U585: 142 entries) get 0x400. A
# Cortex-M33 part with a smaller table (e.g. STM32L5) can pass HEADER_SIZE
# 0x200 together with VECTOR_COUNT or VECTOR_ALIGNMENT.
function(launchcore_get_default_image_header_size out_var cpu)
  string(TOLOWER "${cpu}" cpu_lower)
  if(cpu_lower STREQUAL "cortex-m7" OR cpu_lower STREQUAL "cortex-m33")
    set(header_size 0x400)
  else()
    set(header_size 0x200)
  endif()
  set(${out_var} "${header_size}" PARENT_SCOPE)
endfunction()

# VTOR alignment, in bytes, that a vector table of vector_count entries
# (16 system exceptions + the part's interrupts) needs: the table size rounded
# up to a power of two, at least 128 bytes.
function(launchcore_get_vector_table_alignment out_var vector_count)
  math(EXPR count "${vector_count}")
  if(count LESS 2 OR count GREATER 512)
    message(FATAL_ERROR "VECTOR_COUNT ${vector_count} is outside 2..512")
  endif()
  set(alignment 128)
  math(EXPR table_bytes "${count} * 4")
  while(alignment LESS table_bytes)
    math(EXPR alignment "${alignment} * 2")
  endwhile()
  set(${out_var} "${alignment}" PARENT_SCOPE)
endfunction()

function(launchcore_apply_arm_options target_name cpu)
  target_compile_options(${target_name} PRIVATE
    -mcpu=${cpu}
    -mthumb
    -ffunction-sections
    -fdata-sections
  )
  get_target_property(target_type ${target_name} TYPE)
  if(NOT target_type STREQUAL "STATIC_LIBRARY")
    target_link_options(${target_name} PRIVATE
      -mcpu=${cpu}
      -mthumb
      -Wl,--gc-sections
    )
  endif()
endfunction()

set(_LAUNCHCORE_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}")
# Crypto sources and helpers (hardware SHA-256, Ed25519 signatures).
include("${CMAKE_CURRENT_LIST_DIR}/launchcore_crypto.cmake")
get_filename_component(_LAUNCHCORE_ROOT_DIR "${_LAUNCHCORE_CMAKE_DIR}/.." ABSOLUTE)

function(_launchcore_read_layout_define config_file define_name out_var)
  file(STRINGS "${config_file}" define_line
       REGEX "^#[ \t]*define[ \t]+${define_name}[ \t]+")
  list(LENGTH define_line define_count)
  if(NOT define_count EQUAL 1)
    message(FATAL_ERROR
      "${config_file} must define ${define_name} exactly once for linker generation")
  endif()
  list(GET define_line 0 define_expr)
  string(REGEX REPLACE
    "^#[ \t]*define[ \t]+${define_name}[ \t]+" "" define_expr "${define_expr}")
  string(REGEX REPLACE "([0-9A-Fa-fx]+)[uUlL]+" "\\1" define_expr "${define_expr}")
  string(REGEX REPLACE "/\\*.*\\*/" "" define_expr "${define_expr}")
  math(EXPR define_value "${define_expr}")
  set(${out_var} "${define_value}" PARENT_SCOPE)
endfunction()

# Generate both GNU ld scripts from the board_config.h memory layout. The BSP
# remains the single source of truth; applications no longer need checked-in
# copies of a linker script just to change partition addresses.
function(launchcore_generate_linker_scripts)
  set(one_value_args BSP_CONFIG LAYOUT_PREFIX OUTPUT_DIRECTORY VECTOR_ALIGNMENT
      VECTOR_COUNT CPU OUT_BOOTLOADER_SCRIPT OUT_APPLICATION_SCRIPT)
  cmake_parse_arguments(LINKER "" "${one_value_args}" "" ${ARGN})
  foreach(required_arg BSP_CONFIG LAYOUT_PREFIX OUTPUT_DIRECTORY
                       OUT_BOOTLOADER_SCRIPT OUT_APPLICATION_SCRIPT)
    if(NOT LINKER_${required_arg})
      message(FATAL_ERROR "launchcore_generate_linker_scripts requires ${required_arg}")
    endif()
  endforeach()

  get_filename_component(layout_file "${LINKER_BSP_CONFIG}" ABSOLUTE)
  _launchcore_read_layout_define("${layout_file}" LAUNCHCORE_INTERNAL_FLASH_BASE lc_flash_base)
  _launchcore_read_layout_define("${layout_file}" LAUNCHCORE_INTERNAL_FLASH_SIZE lc_flash_size)
  _launchcore_read_layout_define("${layout_file}" LAUNCHCORE_INTERNAL_SRAM_BASE lc_ram_base)
  _launchcore_read_layout_define("${layout_file}" LAUNCHCORE_INTERNAL_SRAM_SIZE lc_ram_size)
  _launchcore_read_layout_define("${layout_file}" LAUNCHCORE_BOOTLOADER_SIZE lc_boot_size)
  _launchcore_read_layout_define("${layout_file}" ${LINKER_LAYOUT_PREFIX}_SLOT_A_BASE lc_slot_base)
  _launchcore_read_layout_define("${layout_file}" ${LINKER_LAYOUT_PREFIX}_SLOT_A_SIZE lc_slot_size)
  _launchcore_read_layout_define("${layout_file}" ${LINKER_LAYOUT_PREFIX}_VECTOR_TABLE lc_vector_table)

  math(EXPR lc_header_size "${lc_vector_table} - ${lc_slot_base}")
  math(EXPR lc_firmware_size "${lc_slot_size} - ${lc_header_size}")
  if(lc_header_size LESS 0 OR lc_firmware_size LESS_EQUAL 0)
    message(FATAL_ERROR "Invalid Slot A/vector-table layout in ${layout_file}")
  endif()
  if(NOT LINKER_VECTOR_ALIGNMENT AND LINKER_VECTOR_COUNT)
    launchcore_get_vector_table_alignment(LINKER_VECTOR_ALIGNMENT "${LINKER_VECTOR_COUNT}")
  elseif(NOT LINKER_VECTOR_ALIGNMENT AND LINKER_CPU)
    launchcore_get_default_image_header_size(LINKER_VECTOR_ALIGNMENT "${LINKER_CPU}")
  endif()
  if(NOT LINKER_VECTOR_ALIGNMENT)
    set(LINKER_VECTOR_ALIGNMENT 0x200)
  endif()
  math(EXPR lc_vector_remainder "${lc_vector_table} % ${LINKER_VECTOR_ALIGNMENT}")
  if(NOT lc_vector_remainder EQUAL 0)
    message(FATAL_ERROR
      "Vector table 0x${lc_vector_table} in ${layout_file} is not aligned to "
      "${LINKER_VECTOR_ALIGNMENT} bytes")
  endif()

  foreach(value flash_base flash_size ram_base ram_size boot_size slot_base
                slot_size vector_table header_size firmware_size)
    math(EXPR LC_${value} "${lc_${value}}" OUTPUT_FORMAT HEXADECIMAL)
  endforeach()
  file(MAKE_DIRECTORY "${LINKER_OUTPUT_DIRECTORY}")
  set(boot_script "${LINKER_OUTPUT_DIRECTORY}/launchcore_bootloader.ld")
  set(app_script "${LINKER_OUTPUT_DIRECTORY}/launchcore_application.ld")
  configure_file("${_LAUNCHCORE_CMAKE_DIR}/linker_bootloader.ld.in"
                 "${boot_script}" @ONLY)
  configure_file("${_LAUNCHCORE_CMAKE_DIR}/linker_application.ld.in"
                 "${app_script}" @ONLY)
  set(${LINKER_OUT_BOOTLOADER_SCRIPT} "${boot_script}" PARENT_SCOPE)
  set(${LINKER_OUT_APPLICATION_SCRIPT} "${app_script}" PARENT_SCOPE)
  # Retain the BSP SRAM capacity for the aggregate memory report. Both images
  # reuse the same SRAM at different times, so their RAM usage is reported
  # independently rather than summed.
  set(LAUNCHCORE_INTERNAL_RAM_SIZE "${lc_ram_size}" PARENT_SCOPE)
endfunction()

# Like _launchcore_read_layout_define, but leaves out_var empty when the
# macro is absent instead of failing.
function(_launchcore_read_optional_layout_define config_file define_name out_var)
  file(STRINGS "${config_file}" define_line
       REGEX "^#[ \t]*define[ \t]+${define_name}[ \t]+")
  if(define_line STREQUAL "")
    set(${out_var} "" PARENT_SCOPE)
    return()
  endif()
  _launchcore_read_layout_define("${config_file}" "${define_name}" define_value)
  set(${out_var} "${define_value}" PARENT_SCOPE)
endfunction()

# Parse a GNU ld size or address ("0x24000000", "320K", "64M", "4096").
function(_launchcore_parse_ld_number text out_var)
  string(STRIP "${text}" text)
  if(NOT text MATCHES "^(0[xX][0-9A-Fa-f]+|[0-9]+)([KkMm]?)$")
    message(FATAL_ERROR "'${text}' is not a linker address or size (use 0x..., decimal, K or M)")
  endif()
  set(suffix "${CMAKE_MATCH_2}")
  math(EXPR value "${CMAKE_MATCH_1}")
  if(suffix MATCHES "^[Kk]$")
    math(EXPR value "${value} * 1024")
  elseif(suffix MATCHES "^[Mm]$")
    math(EXPR value "${value} * 1048576")
  endif()
  set(${out_var} "${value}" PARENT_SCOPE)
endfunction()

# Generate one application linker script per slot from
# cmake/linker_application_slot.ld.in. Execute-in-place and internal-flash
# images run at the address they were linked for, so every slot gets its own
# link; the slot base check in the bootloader refuses an image linked for a
# different slot. RAM can be split over any number of named regions, with the
# usual Cortex-M7 placements (ITCM code, DTCM data, a non-cacheable DMA
# region, external RAM) and an optional no-init LaunchCore boot-info block.
#
#   launchcore_generate_slot_linker_scripts(
#     BSP_CONFIG <board_config.h> LAYOUT_PREFIX <prefix>
#     OUTPUT_DIRECTORY <dir> SLOTS A B [...]
#     OUT_APPLICATION_SCRIPTS <var>             # list, same order as SLOTS
#     [CPU cortex-m7]                           # default header size/alignment
#     [HEADER_SIZE <bytes>] [VECTOR_ALIGNMENT <bytes>]
#     [VECTOR_COUNT <entries>]                  # derive alignment/header from the part
#     [REGIONS "NAME:ATTR:ORIGIN:LENGTH" ...]   # default FIRMWARE_RAM = internal SRAM
#     [DATA_REGION <name>] [STACK_REGION <name>]
#     [ITCM_REGION <name> [ITCM_RESERVE <bytes>]] [DTCM_REGION <name>]
#     [DMA_REGION <name>] [EXT_RAM_REGION <name>] [FLASH_CODE_REGION <name>]
#     [FAST_OBJECTS <archive:member>...] [FLASH_OBJECTS <archive:member>...]
#     [FAST_FUNCTIONS <name>...]
#     [BOOT_INFO_REGION <name>] [BOOT_INFO_ADDRESS <addr>] [BOOT_INFO_SIZE <bytes>]
#     [HEAP_SIZE <bytes>] [STACK_SIZE <bytes>]
#     [SECTIONS_INCLUDE <file.ld> ...]
#     [OUT_BOOTLOADER_SCRIPT <var>] [OUT_HEADER_SIZE <var>] [OUT_VECTOR_TABLES <var>])
#
# Slot <S> is read from <prefix>_SLOT_<S>_BASE and <prefix>_SLOT_<S>_SIZE. The
# header size is HEADER_SIZE, else <prefix>_IMAGE_HEADER_BYTES, else
# <prefix>_VECTOR_TABLE - <prefix>_SLOT_A_BASE, else what VECTOR_COUNT needs
# (at least 0x200), else the CPU default. The vector table must be aligned to
# VECTOR_ALIGNMENT, else to what VECTOR_COUNT needs, else to the CPU default;
# a misaligned table fails the configure step. Any
# <prefix>_VECTOR_TABLE (slot A) or <prefix>_SLOT_<S>_VECTOR_TABLE that the
# BSP defines must agree with it. docs/memory_maps.md documents the sections.
# FAST_FUNCTIONS are single functions by name, for code that cannot carry the
# LAUNCHCORE_FAST macro: generated interrupt handlers, HAL and DMA callbacks.
# FLASH_CODE_REGION holds the LAUNCHCORE_FLASH_FAST functions; FAST_OBJECTS and
# FLASH_OBJECTS move whole object files, e.g. "*libm*.a:*sinf*", to the fast
# regions (docs/fast_functions.md).
function(launchcore_generate_slot_linker_scripts)
  set(one_value_args BSP_CONFIG LAYOUT_PREFIX OUTPUT_DIRECTORY CPU HEADER_SIZE
      VECTOR_ALIGNMENT VECTOR_COUNT DATA_REGION STACK_REGION ITCM_REGION ITCM_RESERVE
      DTCM_REGION DMA_REGION EXT_RAM_REGION FLASH_CODE_REGION BOOT_INFO_REGION BOOT_INFO_ADDRESS
      BOOT_INFO_SIZE HEAP_SIZE STACK_SIZE OUT_APPLICATION_SCRIPTS
      OUT_BOOTLOADER_SCRIPT OUT_HEADER_SIZE OUT_VECTOR_TABLES)
  set(multi_value_args SLOTS REGIONS SECTIONS_INCLUDE FAST_OBJECTS FLASH_OBJECTS FAST_FUNCTIONS)
  cmake_parse_arguments(SL "" "${one_value_args}" "${multi_value_args}" ${ARGN})
  if(SL_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR
      "launchcore_generate_slot_linker_scripts: unknown arguments ${SL_UNPARSED_ARGUMENTS}")
  endif()
  foreach(required_arg BSP_CONFIG LAYOUT_PREFIX OUTPUT_DIRECTORY SLOTS
                       OUT_APPLICATION_SCRIPTS)
    if(NOT SL_${required_arg})
      message(FATAL_ERROR "launchcore_generate_slot_linker_scripts requires ${required_arg}")
    endif()
  endforeach()
  get_filename_component(layout_file "${SL_BSP_CONFIG}" ABSOLUTE)
  set(prefix "${SL_LAYOUT_PREFIX}")

  # ---- image header / vector table placement
  set(header_size "")
  if(SL_HEADER_SIZE)
    math(EXPR header_size "${SL_HEADER_SIZE}")
  endif()
  if(header_size STREQUAL "")
    _launchcore_read_optional_layout_define("${layout_file}" ${prefix}_IMAGE_HEADER_BYTES header_size)
  endif()
  _launchcore_read_optional_layout_define("${layout_file}" ${prefix}_VECTOR_TABLE slot_a_vector)
  if(header_size STREQUAL "" AND NOT slot_a_vector STREQUAL "")
    _launchcore_read_layout_define("${layout_file}" ${prefix}_SLOT_A_BASE slot_a_base)
    math(EXPR header_size "${slot_a_vector} - ${slot_a_base}")
  endif()
  set(count_alignment "")
  if(SL_VECTOR_COUNT)
    launchcore_get_vector_table_alignment(count_alignment "${SL_VECTOR_COUNT}")
  endif()
  if(header_size STREQUAL "")
    if(NOT count_alignment STREQUAL "")
      set(header_size 512)
      if(count_alignment GREATER header_size)
        set(header_size "${count_alignment}")
      endif()
    elseif(SL_CPU)
      launchcore_get_default_image_header_size(header_size "${SL_CPU}")
    else()
      set(header_size 0x200)
    endif()
    math(EXPR header_size "${header_size}")
  endif()
  if(SL_VECTOR_ALIGNMENT)
    math(EXPR vector_alignment "${SL_VECTOR_ALIGNMENT}")
  elseif(NOT count_alignment STREQUAL "")
    set(vector_alignment "${count_alignment}")
  elseif(SL_CPU)
    launchcore_get_default_image_header_size(vector_alignment "${SL_CPU}")
    math(EXPR vector_alignment "${vector_alignment}")
  else()
    set(vector_alignment 512)
  endif()
  math(EXPR alignment_check "${vector_alignment} & (${vector_alignment} - 1)")
  if(vector_alignment LESS 128 OR NOT alignment_check EQUAL 0)
    message(FATAL_ERROR "VECTOR_ALIGNMENT must be a power of two of at least 128 bytes")
  endif()
  # struct launchcore_image_header is 192 bytes; it must fit in front of the table.
  if(header_size LESS 192)
    message(FATAL_ERROR "Image header size ${header_size} is smaller than the 192-byte LaunchCore header")
  endif()

  # ---- memory regions
  set(region_names "")
  if(SL_REGIONS)
    foreach(region_spec IN LISTS SL_REGIONS)
      string(REPLACE ":" ";" region_fields "${region_spec}")
      list(LENGTH region_fields field_count)
      if(NOT field_count EQUAL 4)
        message(FATAL_ERROR "Region '${region_spec}' must be NAME:ATTRIBUTES:ORIGIN:LENGTH")
      endif()
      list(GET region_fields 0 region_name)
      list(GET region_fields 1 region_attr)
      list(GET region_fields 2 region_origin)
      list(GET region_fields 3 region_length)
      if(NOT region_name MATCHES "^[A-Za-z_][A-Za-z0-9_]*$" OR
         region_name STREQUAL "FIRMWARE_FLASH" OR
         region_name STREQUAL "LAUNCHCORE_BOOT_INFO")
        message(FATAL_ERROR "Invalid or reserved linker region name '${region_name}'")
      endif()
      if(region_name IN_LIST region_names)
        message(FATAL_ERROR "Linker region '${region_name}' is listed twice")
      endif()
      list(APPEND region_names "${region_name}")
      set(region_${region_name}_attr "${region_attr}")
      _launchcore_parse_ld_number("${region_origin}" region_${region_name}_origin)
      _launchcore_parse_ld_number("${region_length}" region_${region_name}_length)
    endforeach()
  else()
    _launchcore_read_layout_define("${layout_file}" LAUNCHCORE_INTERNAL_SRAM_BASE sram_base)
    _launchcore_read_layout_define("${layout_file}" LAUNCHCORE_INTERNAL_SRAM_SIZE sram_size)
    set(region_names FIRMWARE_RAM)
    set(region_FIRMWARE_RAM_attr rwx)
    set(region_FIRMWARE_RAM_origin "${sram_base}")
    set(region_FIRMWARE_RAM_length "${sram_size}")
  endif()
  list(LENGTH region_names region_count)
  if(NOT SL_DATA_REGION)
    if(NOT region_count EQUAL 1)
      message(FATAL_ERROR "DATA_REGION is required when more than one region is listed")
    endif()
    list(GET region_names 0 SL_DATA_REGION)
  endif()
  if(NOT SL_STACK_REGION)
    set(SL_STACK_REGION "${SL_DATA_REGION}")
  endif()
  foreach(role DATA STACK ITCM DTCM DMA EXT_RAM FLASH_CODE BOOT_INFO)
    if(SL_${role}_REGION AND NOT SL_${role}_REGION IN_LIST region_names)
      message(FATAL_ERROR "${role}_REGION '${SL_${role}_REGION}' is not one of the REGIONS")
    endif()
  endforeach()

  # ---- boot-info block: carved out of the start or end of its host region
  set(boot_info_enabled FALSE)
  if(SL_BOOT_INFO_REGION OR NOT "${SL_BOOT_INFO_ADDRESS}" STREQUAL "")
    set(boot_info_enabled TRUE)
    if(SL_BOOT_INFO_SIZE)
      math(EXPR boot_info_size "${SL_BOOT_INFO_SIZE}")
    else()
      set(boot_info_size 128)
    endif()
    math(EXPR boot_info_misalign "${boot_info_size} % 8")
    # launchcore_boot_info_t (docs/boot_info.md) is 96 bytes in version 1.0 and
    # 104 in 1.1; a 96-byte region gets the 1.0 part only.
    if(boot_info_size LESS 96 OR NOT boot_info_misalign EQUAL 0)
      message(FATAL_ERROR "BOOT_INFO_SIZE must be a multiple of 8 and at least 96 bytes")
    endif()
    set(boot_info_host "")
    if(NOT "${SL_BOOT_INFO_ADDRESS}" STREQUAL "")
      _launchcore_parse_ld_number("${SL_BOOT_INFO_ADDRESS}" boot_info_address)
      foreach(region_name IN LISTS region_names)
        math(EXPR region_end "${region_${region_name}_origin} + ${region_${region_name}_length}")
        math(EXPR boot_info_end "${boot_info_address} + ${boot_info_size}")
        if(boot_info_address EQUAL region_${region_name}_origin OR region_end EQUAL boot_info_end)
          set(boot_info_host "${region_name}")
          break()
        endif()
      endforeach()
      if(boot_info_host STREQUAL "")
        message(FATAL_ERROR
          "BOOT_INFO_ADDRESS must be the first or last ${boot_info_size} bytes of one of the REGIONS")
      endif()
      if(SL_BOOT_INFO_REGION AND NOT SL_BOOT_INFO_REGION STREQUAL boot_info_host)
        message(FATAL_ERROR "BOOT_INFO_ADDRESS is not at the start or end of ${SL_BOOT_INFO_REGION}")
      endif()
    else()
      set(boot_info_host "${SL_BOOT_INFO_REGION}")
      set(boot_info_address "${region_${boot_info_host}_origin}")
    endif()
    if(boot_info_size GREATER_EQUAL region_${boot_info_host}_length)
      message(FATAL_ERROR "BOOT_INFO_SIZE does not fit in region ${boot_info_host}")
    endif()
    if(boot_info_address EQUAL region_${boot_info_host}_origin)
      math(EXPR region_${boot_info_host}_origin "${region_${boot_info_host}_origin} + ${boot_info_size}")
    endif()
    math(EXPR region_${boot_info_host}_length "${region_${boot_info_host}_length} - ${boot_info_size}")
  endif()

  set(LC_memory_regions "")
  foreach(region_name IN LISTS region_names)
    math(EXPR origin_hex "${region_${region_name}_origin}" OUTPUT_FORMAT HEXADECIMAL)
    math(EXPR length_hex "${region_${region_name}_length}" OUTPUT_FORMAT HEXADECIMAL)
    string(APPEND LC_memory_regions
      "  ${region_name} (${region_${region_name}_attr}) : ORIGIN = ${origin_hex}, LENGTH = ${length_hex}\n")
  endforeach()
  set(LC_boot_info_section "")
  if(boot_info_enabled)
    math(EXPR boot_info_address_hex "${boot_info_address}" OUTPUT_FORMAT HEXADECIMAL)
    math(EXPR boot_info_size_hex "${boot_info_size}" OUTPUT_FORMAT HEXADECIMAL)
    string(APPEND LC_memory_regions
      "  LAUNCHCORE_BOOT_INFO (rw) : ORIGIN = ${boot_info_address_hex}, LENGTH = ${boot_info_size_hex}\n")
    set(LC_boot_info_section
"  /* Bootloader-to-application handoff (docs/boot_info.md). No-init: the
   * startup code must neither load nor zero it. */
  .launchcore_boot_info (NOLOAD) :
  {
    __launchcore_boot_info_start = .;
    . = . + ${boot_info_size_hex};
    __launchcore_boot_info_end = .;
  } > LAUNCHCORE_BOOT_INFO
  __launchcore_boot_info_size = __launchcore_boot_info_end - __launchcore_boot_info_start;
")
  endif()

  # ---- optional placements; content for an absent region falls back to the
  # generic sections, or is refused when it would be silently wrong.
  set(LC_data_region "${SL_DATA_REGION}")
  set(LC_stack_region "${SL_STACK_REGION}")
  set(LC_text_extra "")
  foreach(kind FAST FLASH)
    set(${kind}_objects "")
    string(TOLOWER "${kind}" section)
    set(${kind}_unwind "    *(.ARM.exidx.${section}_text* .ARM.extab.${section}_text*)\n")
    foreach(object IN LISTS SL_${kind}_OBJECTS)
      string(APPEND ${kind}_objects "    ${object}(.text .text.* .rodata .rodata.*)\n")
      string(APPEND ${kind}_unwind "    ${object}(.ARM.exidx* .ARM.extab*)\n")
    endforeach()
  endforeach()
  set(LC_data_extra "")
  set(LC_bss_extra "")
  set(LC_asserts "")
  foreach(function IN LISTS SL_FAST_FUNCTIONS)
    if(NOT function MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
      message(FATAL_ERROR "FAST_FUNCTIONS: '${function}' is not a function name")
    endif()
    string(APPEND FAST_objects "    *(.text.${function} .text.${function}.*)\n")
    string(APPEND FAST_unwind
      "    *(.ARM.exidx.text.${function} .ARM.exidx.text.${function}.* .ARM.extab.text.${function} .ARM.extab.text.${function}.*)\n")
    if(SL_ITCM_REGION)
      # Still in the slot: compiled without -ffunction-sections, or a handler
      # nobody wrote (then it is the startup file's default handler). 0: not
      # used, the linker dropped it.
      string(APPEND LC_asserts
        "ASSERT(DEFINED(${function}) ? (${function} == 0 || (${function} >= __fast_text_start && ${function} < __fast_text_end)) : 1, \"FAST_FUNCTIONS: ${function} did not move to ${SL_ITCM_REGION}\")\n")
    endif()
  endforeach()
  if(SL_ITCM_REGION)
    if(SL_ITCM_RESERVE)
      math(EXPR itcm_reserve "${SL_ITCM_RESERVE}" OUTPUT_FORMAT HEXADECIMAL)
    else()
      set(itcm_reserve 0x0)
    endif()
    set(LC_itcm_section
"  /* Copied from the slot to ${SL_ITCM_REGION} by the startup code:
   * __itcm_load -> __itcm_start..__itcm_end. */
  .itcm_text :
  {
    . = ALIGN(8); __itcm_start = .; . = . + ${itcm_reserve};
    *(.itcm_text) *(.itcm_text*)
    . = ALIGN(8); __itcm_end = .;
  } > ${SL_ITCM_REGION} AT > FIRMWARE_FLASH
  __itcm_load = LOADADDR(.itcm_text);
  /* LAUNCHCORE_FAST functions, copied in the same way. Before .text, so that
   * the object patterns match first. Their C++ and Rust unwind tables cannot
   * reach from the slot to here and are dropped. */
  /DISCARD/ :
  {
${FAST_unwind}  }
  .fast_text :
  {
    . = ALIGN(8); __fast_text_start = .;
    *(.fast_text) *(.fast_text.*)
${FAST_objects}    . = ALIGN(8); __fast_text_end = .;
  } > ${SL_ITCM_REGION} AT > FIRMWARE_FLASH
  __fast_text_load = LOADADDR(.fast_text);
")
  else()
    string(APPEND LC_text_extra "    *(.itcm_text) *(.itcm_text*) *(.fast_text) *(.fast_text.*)\n")
    set(LC_itcm_section
"  PROVIDE(__itcm_start = _etext);
  PROVIDE(__itcm_end = _etext);
  PROVIDE(__itcm_load = _etext);
")
  endif()
  if(SL_FLASH_CODE_REGION)
    set(LC_flash_code_section
"  /* LAUNCHCORE_FLASH_FAST functions: run from ${SL_FLASH_CODE_REGION}, where
   * launchcore_fast_flash_install() puts them. Without unwind tables. */
  /DISCARD/ :
  {
${FLASH_unwind}  }
  .flash_text :
  {
    . = ALIGN(32); __flash_text_start = .;
    *(.flash_text) *(.flash_text.*)
${FLASH_objects}    . = ALIGN(32); __flash_text_end = .;
  } > ${SL_FLASH_CODE_REGION} AT > FIRMWARE_FLASH
  __flash_text_load = LOADADDR(.flash_text);
  __flash_text_region_start = ORIGIN(${SL_FLASH_CODE_REGION});
  __flash_text_region_end = ORIGIN(${SL_FLASH_CODE_REGION}) + LENGTH(${SL_FLASH_CODE_REGION});
")
  else()
    string(APPEND LC_text_extra "    *(.flash_text) *(.flash_text.*)\n")
    set(LC_flash_code_section "")
  endif()
  if(SL_DTCM_REGION)
    set(LC_dtcm_data_section
"  /* Copied by the startup code: __dtcm_data_load -> __dtcm_data_start..end. */
  .dtcm_data :
  {
    . = ALIGN(4); __dtcm_data_start = .;
    *(.dtcm) *(.dtcm.*) *(.dtcm_data) *(.dtcm_data.*)
    . = ALIGN(4); __dtcm_data_end = .;
  } > ${SL_DTCM_REGION} AT > FIRMWARE_FLASH
  __dtcm_data_load = LOADADDR(.dtcm_data);
")
    set(LC_dtcm_bss_section
"  .dtcm_bss (NOLOAD) :
  {
    . = ALIGN(8); __dtcm_bss_start = .;
    *(.dtcm_bss) *(.dtcm_bss*)
    . = ALIGN(8); __dtcm_bss_end = .;
  } > ${SL_DTCM_REGION}
")
  else()
    set(LC_data_extra "    *(.dtcm) *(.dtcm.*) *(.dtcm_data) *(.dtcm_data.*)\n")
    set(LC_bss_extra "    *(.dtcm_bss) *(.dtcm_bss*)\n")
    set(LC_dtcm_data_section
"  PROVIDE(__dtcm_data_start = __data_start);
  PROVIDE(__dtcm_data_end = __data_start);
  PROVIDE(__dtcm_data_load = __data_source);
")
    set(LC_dtcm_bss_section
"  PROVIDE(__dtcm_bss_start = __bss_end);
  PROVIDE(__dtcm_bss_end = __bss_end);
")
  endif()
  if(SL_DMA_REGION)
    set(dma_region "${SL_DMA_REGION}")
  else()
    set(dma_region "${SL_DATA_REGION}")
    string(APPEND LC_asserts
      "ASSERT(SIZEOF(.dma_nocache) == 0, \"objects placed in .dma_nocache/.dma_buffer but no DMA_REGION is configured\")\n")
  endif()
  set(LC_dma_section
"  /* Non-cacheable DMA buffers: the MPU must map this region non-cacheable. */
  .dma_nocache (NOLOAD) : ALIGN(32)
  {
    __dma_nocache_start = .;
    *(.dma_nocache) *(.dma_nocache*) *(.dma_buffer) *(.dma_buffer*)
    . = ALIGN(32); __dma_nocache_end = .;
  } > ${dma_region}
  PROVIDE(__dma_buffer_start = __dma_nocache_start);
  PROVIDE(__dma_buffer_end = __dma_nocache_end);
")
  if(SL_EXT_RAM_REGION)
    set(ext_region "${SL_EXT_RAM_REGION}")
  else()
    set(ext_region "${SL_DATA_REGION}")
    string(APPEND LC_asserts
      "ASSERT(SIZEOF(.ext_ram) == 0, \"objects placed in .ext_ram/.ext_bss but no EXT_RAM_REGION is configured\")\n")
  endif()
  set(LC_ext_ram_section
"  /* External RAM, zeroed by the application once the memory is known good. */
  .ext_ram (NOLOAD) : ALIGN(32)
  {
    __ext_ram_start = .;
    *(.ext_ram) *(.ext_ram*) *(.ext_bss) *(.ext_bss*)
    . = ALIGN(32); __ext_ram_end = .;
  } > ${ext_region}
  PROVIDE(__ext_bss_start = __ext_ram_start);
  PROVIDE(__ext_bss_end = __ext_ram_end);
")
  set(LC_sections_includes "")
  foreach(include_file IN LISTS SL_SECTIONS_INCLUDE)
    get_filename_component(include_file "${include_file}" ABSOLUTE)
    string(APPEND LC_sections_includes "  INCLUDE \"${include_file}\"\n")
  endforeach()
  if(SL_STACK_REGION STREQUAL SL_DATA_REGION)
    set(LC_data_region_stack " + _Min_Stack_Size")
    set(LC_stack_section "")
  else()
    set(LC_data_region_stack "")
    set(LC_stack_section
"  /* Main stack: _estack is the top of ${SL_STACK_REGION}; this only reserves room. */
  ._msp_stack (NOLOAD) :
  {
    . = ALIGN(8); . = . + _Min_Stack_Size; . = ALIGN(8);
  } > ${SL_STACK_REGION}
")
  endif()
  if("${SL_HEAP_SIZE}" STREQUAL "")
    set(SL_HEAP_SIZE 0x200)
  endif()
  if("${SL_STACK_SIZE}" STREQUAL "")
    set(SL_STACK_SIZE 0x400)
  endif()
  math(EXPR LC_heap_size "${SL_HEAP_SIZE}" OUTPUT_FORMAT HEXADECIMAL)
  math(EXPR LC_stack_size "${SL_STACK_SIZE}" OUTPUT_FORMAT HEXADECIMAL)
  math(EXPR LC_header_size "${header_size}" OUTPUT_FORMAT HEXADECIMAL)
  math(EXPR LC_vector_alignment "${vector_alignment}" OUTPUT_FORMAT HEXADECIMAL)

  # ---- one script per slot
  file(MAKE_DIRECTORY "${SL_OUTPUT_DIRECTORY}")
  set(app_scripts "")
  set(vector_tables "")
  foreach(slot IN LISTS SL_SLOTS)
    if(NOT slot MATCHES "^[A-Za-z0-9_]+$")
      message(FATAL_ERROR "Invalid slot name '${slot}'")
    endif()
    _launchcore_read_layout_define("${layout_file}" ${prefix}_SLOT_${slot}_BASE slot_base)
    _launchcore_read_layout_define("${layout_file}" ${prefix}_SLOT_${slot}_SIZE slot_size)
    math(EXPR vector_table "${slot_base} + ${header_size}")
    math(EXPR firmware_size "${slot_size} - ${header_size}")
    if(firmware_size LESS_EQUAL 0)
      message(FATAL_ERROR "Slot ${slot} in ${layout_file} is smaller than the image header")
    endif()
    _launchcore_read_optional_layout_define("${layout_file}"
      ${prefix}_SLOT_${slot}_VECTOR_TABLE declared_vector)
    if(declared_vector STREQUAL "" AND slot STREQUAL "A")
      set(declared_vector "${slot_a_vector}")
    endif()
    if(NOT declared_vector STREQUAL "" AND NOT declared_vector EQUAL vector_table)
      math(EXPR declared_hex "${declared_vector}" OUTPUT_FORMAT HEXADECIMAL)
      math(EXPR expected_hex "${vector_table}" OUTPUT_FORMAT HEXADECIMAL)
      message(FATAL_ERROR
        "Slot ${slot} vector table ${declared_hex} in ${layout_file} does not equal "
        "the slot base + ${LC_header_size}-byte header (${expected_hex})")
    endif()
    math(EXPR vector_remainder "${vector_table} % ${vector_alignment}")
    if(NOT vector_remainder EQUAL 0)
      math(EXPR vector_hex "${vector_table}" OUTPUT_FORMAT HEXADECIMAL)
      message(FATAL_ERROR
        "Slot ${slot} vector table ${vector_hex} in ${layout_file} is not aligned to "
        "${LC_vector_alignment} bytes")
    endif()
    set(LC_slot_name "${slot}")
    math(EXPR LC_slot_base "${slot_base}" OUTPUT_FORMAT HEXADECIMAL)
    math(EXPR LC_vector_table "${vector_table}" OUTPUT_FORMAT HEXADECIMAL)
    math(EXPR LC_firmware_size "${firmware_size}" OUTPUT_FORMAT HEXADECIMAL)
    set(app_script "${SL_OUTPUT_DIRECTORY}/launchcore_application_slot${slot}.ld")
    configure_file("${_LAUNCHCORE_CMAKE_DIR}/linker_application_slot.ld.in"
                   "${app_script}" @ONLY)
    list(APPEND app_scripts "${app_script}")
    list(APPEND vector_tables "${LC_vector_table}")
    set(${SL_OUT_APPLICATION_SCRIPTS}_${slot} "${app_script}" PARENT_SCOPE)
  endforeach()
  set(${SL_OUT_APPLICATION_SCRIPTS} "${app_scripts}" PARENT_SCOPE)
  if(SL_OUT_HEADER_SIZE)
    set(${SL_OUT_HEADER_SIZE} "${LC_header_size}" PARENT_SCOPE)
  endif()
  if(SL_OUT_VECTOR_TABLES)
    set(${SL_OUT_VECTOR_TABLES} "${vector_tables}" PARENT_SCOPE)
  endif()

  # ---- optional bootloader script, kept clear of the boot-info block
  if(SL_OUT_BOOTLOADER_SCRIPT)
    _launchcore_read_layout_define("${layout_file}" LAUNCHCORE_INTERNAL_FLASH_BASE lc_flash_base)
    _launchcore_read_layout_define("${layout_file}" LAUNCHCORE_INTERNAL_SRAM_BASE lc_ram_base)
    _launchcore_read_layout_define("${layout_file}" LAUNCHCORE_INTERNAL_SRAM_SIZE lc_ram_size)
    _launchcore_read_layout_define("${layout_file}" LAUNCHCORE_BOOTLOADER_SIZE lc_boot_size)
    set(LAUNCHCORE_INTERNAL_RAM_SIZE "${lc_ram_size}" PARENT_SCOPE)
    if(boot_info_enabled)
      math(EXPR ram_end "${lc_ram_base} + ${lc_ram_size}")
      math(EXPR boot_info_end "${boot_info_address} + ${boot_info_size}")
      if(boot_info_address EQUAL lc_ram_base)
        math(EXPR lc_ram_base "${lc_ram_base} + ${boot_info_size}")
        math(EXPR lc_ram_size "${lc_ram_size} - ${boot_info_size}")
      elseif(boot_info_end EQUAL ram_end)
        math(EXPR lc_ram_size "${lc_ram_size} - ${boot_info_size}")
      elseif(boot_info_address LESS ram_end AND boot_info_end GREATER lc_ram_base)
        message(FATAL_ERROR
          "The boot-info block overlaps the middle of the bootloader SRAM; place it "
          "at the start or end of LAUNCHCORE_INTERNAL_SRAM or outside it")
      endif()
    endif()
    foreach(value flash_base ram_base ram_size boot_size)
      math(EXPR LC_${value} "${lc_${value}}" OUTPUT_FORMAT HEXADECIMAL)
    endforeach()
    set(boot_script "${SL_OUTPUT_DIRECTORY}/launchcore_bootloader.ld")
    configure_file("${_LAUNCHCORE_CMAKE_DIR}/linker_bootloader.ld.in" "${boot_script}" @ONLY)
    set(${SL_OUT_BOOTLOADER_SCRIPT} "${boot_script}" PARENT_SCOPE)
  endif()
endfunction()

function(launchcore_add_memory_report)
  set(one_value_args NAME BOOTLOADER_TARGET APPLICATION_TARGET
      BOOTLOADER_BINARY FIRMWARE_BINARY TOTAL_FLASH_SIZE
      BOOTLOADER_CAPACITY FIRMWARE_CAPACITY RAM_CAPACITY)
  cmake_parse_arguments(REPORT "" "${one_value_args}" "" ${ARGN})
  set(required_args NAME BOOTLOADER_TARGET APPLICATION_TARGET
      BOOTLOADER_BINARY FIRMWARE_BINARY TOTAL_FLASH_SIZE
      BOOTLOADER_CAPACITY FIRMWARE_CAPACITY)
  foreach(required_arg IN LISTS required_args)
    if(NOT REPORT_${required_arg})
      message(FATAL_ERROR "launchcore_add_memory_report requires ${required_arg}")
    endif()
  endforeach()
  if(NOT REPORT_RAM_CAPACITY)
    set(REPORT_RAM_CAPACITY "${LAUNCHCORE_INTERNAL_RAM_SIZE}")
  endif()
  if(NOT REPORT_RAM_CAPACITY)
    message(FATAL_ERROR
      "launchcore_add_memory_report requires RAM_CAPACITY when linker scripts "
      "were not generated by launchcore_generate_linker_scripts")
  endif()
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_custom_target(${REPORT_NAME} ALL
    COMMAND "${Python3_EXECUTABLE}" "${_LAUNCHCORE_ROOT_DIR}/tools/memory_report.py"
      --bootloader "${REPORT_BOOTLOADER_BINARY}"
      --firmware "${REPORT_FIRMWARE_BINARY}"
      --bootloader-elf "$<TARGET_FILE:${REPORT_BOOTLOADER_TARGET}>"
      --firmware-elf "$<TARGET_FILE:${REPORT_APPLICATION_TARGET}>"
      --size-tool "${CMAKE_SIZE}"
      --bootloader-capacity "${REPORT_BOOTLOADER_CAPACITY}"
      --firmware-capacity "${REPORT_FIRMWARE_CAPACITY}"
      --total-flash "${REPORT_TOTAL_FLASH_SIZE}"
      --ram-capacity "${REPORT_RAM_CAPACITY}"
    DEPENDS ${REPORT_BOOTLOADER_TARGET} ${REPORT_APPLICATION_TARGET}
    VERBATIM)
endfunction()

# First stage for two bootloader copies (docs/two_bootloader_copies.md).
#
#   launchcore_add_first_stage(<target>
#     COPY_A <addr> COPY_B <addr> COPY_SIZE <bytes>   flash sectors of the copies
#     RAM_BASE <addr>       where the bootloader is loaded and runs
#     HANDOFF <addr>        LAUNCHCORE_FIRST_STAGE_HANDOFF
#     STACK <addr>          top of the first stage's own small stack (not in RAM_BASE..)
#     [CHIP <family>]       STM32H7 (default), STM32G4, STM32H5, STM32U5, STM32L5
#     [SYSTEM_LOADER <addr>] the ROM loader started when no copy is good; default
#                           per family (STM32H5: 0x0BF97000, H543/553 need 0x0BFA4000)
#     [BASE <addr>]         default 0x08000000
#     [CPU <cpu>])          default: cortex-m7 for STM32H7, cortex-m4 for STM32G4,
#                           cortex-m33 for the others
#
# Makes <target>.bin next to the ELF.
function(launchcore_add_first_stage target)
  cmake_parse_arguments(FS "" "COPY_A;COPY_B;COPY_SIZE;RAM_BASE;HANDOFF;STACK;CHIP;SYSTEM_LOADER;BASE;CPU" "" ${ARGN})
  foreach(_arg COPY_A COPY_B COPY_SIZE RAM_BASE HANDOFF STACK)
    if("${FS_${_arg}}" STREQUAL "")
      message(FATAL_ERROR "launchcore_add_first_stage requires ${_arg}")
    endif()
  endforeach()
  if(NOT FS_CHIP)
    set(FS_CHIP STM32H7)
  endif()
  set(_chips STM32H7 STM32G4 STM32H5 STM32U5 STM32L5)
  if(NOT FS_CHIP IN_LIST _chips)
    message(FATAL_ERROR "launchcore_add_first_stage: CHIP ${FS_CHIP} is not one of ${_chips}")
  endif()
  if(NOT FS_BASE)
    set(FS_BASE 0x08000000)
  endif()
  # The first stage's stack (its top 8 bytes hold the NMI note on the ECC
  # chips; it needs far less than 512 bytes) must not overlap where the
  # bootloader is loaded or the hand-off block.
  math(EXPR _stack "${FS_STACK}")
  math(EXPR _stack_low "${FS_STACK} - 512")
  math(EXPR _ram "${FS_RAM_BASE}")
  math(EXPR _ram_end "${FS_RAM_BASE} + ${FS_COPY_SIZE}")
  math(EXPR _handoff "${FS_HANDOFF}")
  math(EXPR _handoff_end "${FS_HANDOFF} + 16")
  if(_stack_low LESS _ram_end AND _stack GREATER _ram)
    message(FATAL_ERROR "launchcore_add_first_stage: STACK ${FS_STACK} (512 bytes below it) overlaps RAM_BASE ${FS_RAM_BASE} + COPY_SIZE")
  endif()
  if(_stack_low LESS _handoff_end AND _stack GREATER _handoff)
    message(FATAL_ERROR "launchcore_add_first_stage: STACK ${FS_STACK} (512 bytes below it) overlaps HANDOFF ${FS_HANDOFF}")
  endif()
  if(NOT FS_CPU)
    if(FS_CHIP STREQUAL "STM32H7")
      set(FS_CPU cortex-m7)
    elseif(FS_CHIP STREQUAL "STM32G4")
      set(FS_CPU cortex-m4)
    else()
      set(FS_CPU cortex-m33)
    endif()
  endif()
  set(_dir "${_LAUNCHCORE_ROOT_DIR}/bootloader/first_stage")
  add_executable(${target} "${_dir}/first_stage.c")
  target_include_directories(${target} PRIVATE "${_LAUNCHCORE_ROOT_DIR}/bootloader/include")
  set(_defs "FIRST_STAGE_CHIP_${FS_CHIP}")
  if(FS_SYSTEM_LOADER)
    list(APPEND _defs "FIRST_STAGE_SYSTEM_LOADER=${FS_SYSTEM_LOADER}u")
  endif()
  foreach(_arg COPY_A COPY_B COPY_SIZE RAM_BASE HANDOFF STACK)
    list(APPEND _defs "FIRST_STAGE_${_arg}=${FS_${_arg}}u")
  endforeach()
  target_compile_definitions(${target} PRIVATE ${_defs})
  # The same code in every build type.
  target_compile_options(${target} PRIVATE -mcpu=${FS_CPU} -mthumb -O1 -g0 -ffreestanding -fno-builtin
    -fno-tree-loop-distribute-patterns -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra)
  target_link_options(${target} PRIVATE -mcpu=${FS_CPU} -mthumb -nostdlib -nostartfiles
    -T "${_dir}/first_stage.ld" "-Wl,--defsym=FIRST_STAGE_BASE=${FS_BASE}" "-Wl,--build-id=none")
  set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${_dir}/first_stage.ld")
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${target}> "$<TARGET_FILE_DIR:${target}>/${target}.bin"
    VERBATIM)
endfunction()
