# LaunchCore crypto and checksum sources and helpers. Included by cmake/launchcore_stm32.cmake
# and the top-level CMakeLists.txt; boards with their own CMake can include it
# directly.
#
#   LAUNCHCORE_SHA256_SOFTWARE_SOURCE   default software SHA-256 (sha256.c)
#   LAUNCHCORE_SHA256_STM32_HAL_SOURCE  STM32 HASH-peripheral SHA-256; use it
#                                       *instead of* sha256.c
#   LAUNCHCORE_CRC32_SOFTWARE_SOURCE    default software CRC-32 (crc32.c)
#   LAUNCHCORE_CRC32_STM32_SOURCE       STM32 CRC-unit CRC-32 (crc32_stm32.c,
#                                       CMSIS device header only); use it
#                                       *instead of* crc32.c
#   LAUNCHCORE_SIGNING_POLICY_SOURCE    signing_policy.c: signing mode, message
#                                       layouts, flags-only image check. The
#                                       bootloader and the application compile it.
#   LAUNCHCORE_SIGNING_AUTH_SOURCE      signing_auth.c: the signature checks of
#                                       images, bundles and provisioning
#                                       records. Bootloader only.
#   LAUNCHCORE_ED25519_SOURCES          Ed25519 verification for
#                                       LAUNCHCORE_SIGNING=1 bootloaders with the
#                                       default (Monocypher) backend; same as
#                                       LAUNCHCORE_ED25519_MONOCYPHER_SOURCES
#   LAUNCHCORE_ED25519_COMPACT_SOURCES  the compact (TweetNaCl) backend: about
#                                       4 KiB instead of 11 KiB, much slower
#   LAUNCHCORE_MONOCYPHER_INCLUDE_DIR   include directories for the backends
#   LAUNCHCORE_TWEETNACL_INCLUDE_DIR
#   LAUNCHCORE_TEST_PUBLIC_KEY_FILE     RFC 8032 test-vector public key (its
#                                       private key is published): host builds
#                                       and BSP template checks only
#
#   launchcore_enable_signing(TARGET <bootloader> KEYS <file.pub>... [BACKEND monocypher|compact]
#                             [ALLOW_TEST_KEY])
#       Makes <bootloader> a signing bootloader: adds the Ed25519 sources of the
#       backend (default monocypher; compact for small bootloader regions),
#       their include directory, LAUNCHCORE_SIGNING=1 and the key table from
#       launchcore_add_signing_public_keys().
#
#   launchcore_add_signing_public_keys(TARGET <target> KEYS <file.pub>... [ALLOW_TEST_KEY])
#       Generates, in the build tree, a C file defining
#       launchcore_signing_public_keys() from the .pub files written by
#       `tools/launchcore_keys.py public` (newest key first) and adds it to
#       <target>. Public keys are not secret: commit the .pub files. The RFC 8032
#       test key is refused unless ALLOW_TEST_KEY is given.
#
#   launchcore_select_sha256_backend(OUT <var> FAMILY <STM32H7|...>
#                                    INCLUDE_DIRS <dirs> DEFINITIONS <defs> SOURCES <hal sources>)
#       "auto" SHA-256 choice: stm32_hal (the HASH peripheral) when HAL include
#       directories and HAL sources are given and the device header of the
#       part named by DEFINITIONS (e.g. STM32H735xx) defines the HASH
#       peripheral; software otherwise. Parts with HASH include STM32H730/H733/
#       H735 (not H723/H725), every STM32H5 (H503 included), STM32U5 and U3;
#       STM32G4 has none.
#
#   launchcore_select_crc32_backend(OUT <var> FAMILY <STM32H7|...>
#                                   INCLUDE_DIRS <dirs> DEFINITIONS <defs>
#                                   [SOURCE_VAR <var>])
#       "auto" CRC-32 choice: stm32 (the CRC unit, crc32_stm32.c) when the
#       CMSIS device header of the part named by DEFINITIONS (found in
#       INCLUDE_DIRS: the CMSIS device and core directories, or the HAL ones,
#       which contain them) defines the CRC unit with a programmable
#       polynomial and input/output reversal; software otherwise. Every
#       STM32G4, H5, H7 and U5 has it. SOURCE_VAR receives the matching
#       source file (LAUNCHCORE_CRC32_STM32_SOURCE or
#       LAUNCHCORE_CRC32_SOFTWARE_SOURCE).
#
#   launchcore_report_no_sign(<what>)
#       Prints the no-sign banner; call it when a board builds with
#       LAUNCHCORE_SIGNING=0.
include_guard(GLOBAL)

get_filename_component(_LAUNCHCORE_CRYPTO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(LAUNCHCORE_SHA256_SOFTWARE_SOURCE "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/sha256.c")
set(LAUNCHCORE_SHA256_STM32_HAL_SOURCE "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/sha256_stm32_hal.c")
set(LAUNCHCORE_CRC32_SOFTWARE_SOURCE "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/crc32.c")
set(LAUNCHCORE_CRC32_STM32_SOURCE "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/crc32_stm32.c")
set(LAUNCHCORE_SIGNING_POLICY_SOURCE "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/signing_policy.c")
set(LAUNCHCORE_SIGNING_AUTH_SOURCE "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/signing_auth.c")
set(LAUNCHCORE_MONOCYPHER_INCLUDE_DIR "${_LAUNCHCORE_CRYPTO_ROOT}/third_party/monocypher")
set(LAUNCHCORE_TWEETNACL_INCLUDE_DIR "${_LAUNCHCORE_CRYPTO_ROOT}/third_party/tweetnacl")
set(LAUNCHCORE_ED25519_MONOCYPHER_SOURCES
    "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/ed25519_verify.c"
    "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/ed25519_monocypher.c"
    "${_LAUNCHCORE_CRYPTO_ROOT}/third_party/monocypher/monocypher.c"
    "${_LAUNCHCORE_CRYPTO_ROOT}/third_party/monocypher/monocypher-ed25519.c")
set(LAUNCHCORE_ED25519_COMPACT_SOURCES
    "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/ed25519_verify.c"
    "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/ed25519_compact.c")
set(LAUNCHCORE_ED25519_SOURCES ${LAUNCHCORE_ED25519_MONOCYPHER_SOURCES})

# Adds the sources and include directory of an Ed25519 backend to a target.
function(launchcore_add_ed25519_backend target backend)
  if(backend STREQUAL "monocypher")
    target_sources(${target} PRIVATE ${LAUNCHCORE_ED25519_MONOCYPHER_SOURCES})
    target_include_directories(${target} PRIVATE "${LAUNCHCORE_MONOCYPHER_INCLUDE_DIR}")
  elseif(backend STREQUAL "compact")
    target_sources(${target} PRIVATE ${LAUNCHCORE_ED25519_COMPACT_SOURCES})
    target_include_directories(${target} PRIVATE "${LAUNCHCORE_TWEETNACL_INCLUDE_DIR}")
  else()
    message(FATAL_ERROR "Ed25519 backend must be monocypher or compact (got '${backend}')")
  endif()
endfunction()
set(LAUNCHCORE_TEST_PUBLIC_KEY_FILE "${_LAUNCHCORE_CRYPTO_ROOT}/tests/fixtures/keys/rfc8032_test1.pub")
# RFC 8032 section 7.1 TEST 1. Its private key is public knowledge.
set(_LAUNCHCORE_TEST_PUBLIC_KEY_HEX "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a")

# Reads one Ed25519 public key (64 hex digits) from a .pub file: a line
# "ed25519:<hex>" (comments start with #), or the bare hex digits.
function(_launchcore_read_public_key file out_var)
  if(NOT EXISTS "${file}")
    message(FATAL_ERROR "Signing public key not found: ${file} "
                        "(export it with tools/launchcore_keys.py public --key-file <keys> --output <file>.pub)")
  endif()
  file(STRINGS "${file}" lines)
  set(found "")
  foreach(line IN LISTS lines)
    string(STRIP "${line}" line)
    string(TOLOWER "${line}" line)
    if(line STREQUAL "" OR line MATCHES "^#")
      continue()
    endif()
    string(REGEX REPLACE "^ed25519:" "" line "${line}")
    if(NOT line MATCHES "^[0-9a-f]+$")
      message(FATAL_ERROR "${file}: '${line}' is not an Ed25519 public key (64 hex digits)")
    endif()
    if(NOT found STREQUAL "")
      message(FATAL_ERROR "${file} holds more than one key; use one .pub file per key")
    endif()
    set(found "${line}")
  endforeach()
  string(LENGTH "${found}" len)
  if(NOT len EQUAL 64)
    message(FATAL_ERROR "${file} must hold one Ed25519 public key of 64 hex digits")
  endif()
  if(found MATCHES "^0+$" OR found MATCHES "^f+$")
    message(FATAL_ERROR "${file} holds a blank (all 0x00/0xFF) key")
  endif()
  set(${out_var} "${found}" PARENT_SCOPE)
endfunction()

function(launchcore_add_signing_public_keys)
  cmake_parse_arguments(ARG "ALLOW_TEST_KEY" "TARGET" "KEYS" ${ARGN})
  if(NOT ARG_TARGET OR NOT ARG_KEYS)
    message(FATAL_ERROR "launchcore_add_signing_public_keys requires TARGET and KEYS")
  endif()
  list(LENGTH ARG_KEYS count)
  if(count GREATER 4)
    message(FATAL_ERROR "At most 4 signing keys (LAUNCHCORE_SIGNING_MAX_KEYS) per bootloader")
  endif()
  set(entries "")
  set(seen "")
  foreach(key_file IN LISTS ARG_KEYS)
    get_filename_component(key_file "${key_file}" ABSOLUTE)
    _launchcore_read_public_key("${key_file}" hex)
    if(hex IN_LIST seen)
      message(FATAL_ERROR "${key_file}: the same public key is listed twice")
    endif()
    list(APPEND seen "${hex}")
    if(hex STREQUAL _LAUNCHCORE_TEST_PUBLIC_KEY_HEX)
      if(NOT ARG_ALLOW_TEST_KEY)
        message(FATAL_ERROR "${key_file} is the RFC 8032 test key, whose private key is public: "
                            "anyone could sign for this bootloader. Generate a key with "
                            "tools/launchcore_keys.py new (ALLOW_TEST_KEY is for host tests only).")
      endif()
      message(STATUS "LaunchCore: ${ARG_TARGET} trusts the public RFC 8032 TEST key (host/template build only)")
    endif()
    set(bytes "")
    foreach(i RANGE 0 62 2)
      string(SUBSTRING "${hex}" ${i} 2 byte)
      string(APPEND bytes "0x${byte}u,")
    endforeach()
    string(APPEND entries "    {{${bytes}}}, /* ${key_file} */\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${key_file}")
  endforeach()
  set(out_dir "${CMAKE_CURRENT_BINARY_DIR}/launchcore_generated")
  set(out_file "${out_dir}/${ARG_TARGET}_signing_public_keys.c")
  string(MAKE_C_IDENTIFIER "${ARG_TARGET}" ident)
  file(MAKE_DIRECTORY "${out_dir}")
  file(CONFIGURE OUTPUT "${out_file}" @ONLY CONTENT
"/* Generated by launchcore_add_signing_public_keys(). Public keys only. */
#include \"launchcore/signing.h\"

static const launchcore_public_key_t launchcore_keys_${ident}[] = {
${entries}};

const launchcore_public_key_t *launchcore_signing_public_keys(size_t *count)
{
    *count = sizeof(launchcore_keys_${ident}) / sizeof(launchcore_keys_${ident}[0]);
    return launchcore_keys_${ident};
}
")
  target_sources(${ARG_TARGET} PRIVATE "${out_file}")
endfunction()

function(launchcore_enable_signing)
  cmake_parse_arguments(ARG "ALLOW_TEST_KEY" "TARGET;BACKEND" "KEYS" ${ARGN})
  if(NOT ARG_BACKEND)
    set(ARG_BACKEND monocypher)
  endif()
  if(NOT ARG_TARGET OR NOT ARG_KEYS)
    message(FATAL_ERROR "launchcore_enable_signing requires TARGET and KEYS "
                        "(or build a no-sign bench bootloader with LAUNCHCORE_SIGNING=0)")
  endif()
  set(allow "")
  if(ARG_ALLOW_TEST_KEY)
    set(allow ALLOW_TEST_KEY)
  endif()
  launchcore_add_ed25519_backend(${ARG_TARGET} ${ARG_BACKEND})
  target_compile_definitions(${ARG_TARGET} PRIVATE LAUNCHCORE_SIGNING=1)
  launchcore_add_signing_public_keys(TARGET ${ARG_TARGET} KEYS ${ARG_KEYS} ${allow})
endfunction()

function(launchcore_select_sha256_backend)
  cmake_parse_arguments(ARG "" "OUT;FAMILY" "INCLUDE_DIRS;DEFINITIONS;SOURCES" ${ARGN})
  set(result software)
  set(why "no STM32 HAL include directories/sources given")
  if(ARG_INCLUDE_DIRS AND ARG_SOURCES AND ARG_FAMILY)
    string(TOLOWER "${ARG_FAMILY}" family)
    include(CheckCSourceCompiles)
    set(CMAKE_REQUIRED_INCLUDES ${ARG_INCLUDE_DIRS})
    set(CMAKE_REQUIRED_DEFINITIONS)
    foreach(def IN LISTS ARG_DEFINITIONS)
      list(APPEND CMAKE_REQUIRED_DEFINITIONS "-D${def}")
    endforeach()
    set(CMAKE_REQUIRED_QUIET ON)
    string(MAKE_C_IDENTIFIER "LAUNCHCORE_HAS_HASH_${family}_${ARG_DEFINITIONS}" cache_var)
    check_c_source_compiles("#include \"${family}xx.h\"
#ifndef HASH
#error no HASH peripheral
#endif
int main(void) { return 0; }" ${cache_var})
    if(${cache_var})
      set(result stm32_hal)
      set(why "the part has the HASH peripheral")
    else()
      set(why "${ARG_FAMILY} part without a HASH peripheral (or header not found)")
    endif()
  endif()
  message(STATUS "LaunchCore SHA-256: ${result} (${why})")
  set(${ARG_OUT} ${result} PARENT_SCOPE)
endfunction()

function(launchcore_select_crc32_backend)
  cmake_parse_arguments(ARG "" "OUT;FAMILY;SOURCE_VAR" "INCLUDE_DIRS;DEFINITIONS" ${ARGN})
  set(result software)
  set(why "no CMSIS include directories given")
  if(ARG_INCLUDE_DIRS AND ARG_FAMILY)
    string(TOLOWER "${ARG_FAMILY}" family)
    include(CheckCSourceCompiles)
    set(CMAKE_REQUIRED_INCLUDES ${ARG_INCLUDE_DIRS})
    set(CMAKE_REQUIRED_DEFINITIONS)
    foreach(def IN LISTS ARG_DEFINITIONS)
      list(APPEND CMAKE_REQUIRED_DEFINITIONS "-D${def}")
    endforeach()
    set(CMAKE_REQUIRED_QUIET ON)
    string(MAKE_C_IDENTIFIER "LAUNCHCORE_HAS_CRC_UNIT_${family}_${ARG_DEFINITIONS}" cache_var)
    check_c_source_compiles("#include \"${family}xx.h\"
#if !defined(CRC) || !defined(CRC_POL_POL) || !defined(CRC_CR_REV_IN) || !defined(CRC_CR_REV_OUT)
#error no CRC unit with a programmable polynomial
#endif
int main(void) { return 0; }" ${cache_var})
    if(${cache_var})
      set(result stm32)
      set(why "the part's CRC unit")
    else()
      set(why "${ARG_FAMILY} part without a usable CRC unit (or CMSIS header not found)")
    endif()
  endif()
  message(STATUS "LaunchCore CRC-32: ${result} (${why})")
  set(${ARG_OUT} ${result} PARENT_SCOPE)
  if(ARG_SOURCE_VAR)
    if(result STREQUAL "stm32")
      set(${ARG_SOURCE_VAR} "${LAUNCHCORE_CRC32_STM32_SOURCE}" PARENT_SCOPE)
    else()
      set(${ARG_SOURCE_VAR} "${LAUNCHCORE_CRC32_SOFTWARE_SOURCE}" PARENT_SCOPE)
    endif()
  endif()
endfunction()

function(launchcore_report_no_sign what)
  message(WARNING
    "\n"
    "  ################################################################\n"
    "  #  LAUNCHCORE NO-SIGN BUILD: ${what}\n"
    "  #  The bootloader checks NO signatures: it runs unsigned and\n"
    "  #  signed images alike and accepts any bundle or provisioning\n"
    "  #  record. Bench boards only: never fly a no-sign bootloader.\n"
    "  ################################################################\n")
endfunction()
