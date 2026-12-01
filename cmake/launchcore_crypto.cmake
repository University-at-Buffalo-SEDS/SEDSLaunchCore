# LaunchCore crypto sources and helpers. Included by cmake/launchcore_stm32.cmake
# and the top-level CMakeLists.txt; boards with their own CMake can include it
# directly.
#
#   LAUNCHCORE_SHA256_SOFTWARE_SOURCE   default software SHA-256 (sha256.c)
#   LAUNCHCORE_SHA256_STM32_HAL_SOURCE  STM32 HASH-peripheral SHA-256; use it
#                                       *instead of* sha256.c
#   LAUNCHCORE_SIGNING_POLICY_SOURCE    signing_policy.c: signing mode, message
#                                       layouts, flags-only image check. The
#                                       bootloader and the application compile it.
#   LAUNCHCORE_SIGNING_AUTH_SOURCE      signing_auth.c: the signature checks of
#                                       images, bundles and provisioning
#                                       records. Bootloader only.
#   LAUNCHCORE_ED25519_SOURCES          Ed25519 verification (ed25519_verify.c
#                                       and the vendored Monocypher) for
#                                       LAUNCHCORE_SIGNING=1 bootloaders
#   LAUNCHCORE_MONOCYPHER_INCLUDE_DIR   include directory for those sources
#   LAUNCHCORE_TEST_PUBLIC_KEY_FILE     RFC 8032 test-vector public key (its
#                                       private key is published): host builds
#                                       and BSP template checks only
#
#   launchcore_enable_signing(TARGET <bootloader> KEYS <file.pub>... [ALLOW_TEST_KEY])
#       Makes <bootloader> a signing bootloader: adds LAUNCHCORE_ED25519_SOURCES,
#       the Monocypher include directory, LAUNCHCORE_SIGNING=1 and the key table
#       from launchcore_add_signing_public_keys().
#
#   launchcore_add_signing_public_keys(TARGET <target> KEYS <file.pub>... [ALLOW_TEST_KEY])
#       Generates, in the build tree, a C file defining
#       launchcore_signing_public_keys() from the .pub files written by
#       `tools/launchcore_keys.py public` (newest key first) and adds it to
#       <target>. Public keys are not secret: commit the .pub files. The RFC 8032
#       test key is refused unless ALLOW_TEST_KEY is given.
#
#   launchcore_report_no_sign(<what>)
#       Prints the no-sign banner; call it when a board builds with
#       LAUNCHCORE_SIGNING=0.
include_guard(GLOBAL)

get_filename_component(_LAUNCHCORE_CRYPTO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(LAUNCHCORE_SHA256_SOFTWARE_SOURCE "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/sha256.c")
set(LAUNCHCORE_SHA256_STM32_HAL_SOURCE "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/sha256_stm32_hal.c")
set(LAUNCHCORE_SIGNING_POLICY_SOURCE "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/signing_policy.c")
set(LAUNCHCORE_SIGNING_AUTH_SOURCE "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/signing_auth.c")
set(LAUNCHCORE_MONOCYPHER_INCLUDE_DIR "${_LAUNCHCORE_CRYPTO_ROOT}/third_party/monocypher")
set(LAUNCHCORE_ED25519_SOURCES
    "${_LAUNCHCORE_CRYPTO_ROOT}/bootloader/src/ed25519_verify.c"
    "${_LAUNCHCORE_CRYPTO_ROOT}/third_party/monocypher/monocypher.c"
    "${_LAUNCHCORE_CRYPTO_ROOT}/third_party/monocypher/monocypher-ed25519.c")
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
  cmake_parse_arguments(ARG "ALLOW_TEST_KEY" "TARGET" "KEYS" ${ARGN})
  if(NOT ARG_TARGET OR NOT ARG_KEYS)
    message(FATAL_ERROR "launchcore_enable_signing requires TARGET and KEYS "
                        "(or build a no-sign bench bootloader with LAUNCHCORE_SIGNING=0)")
  endif()
  set(allow "")
  if(ARG_ALLOW_TEST_KEY)
    set(allow ALLOW_TEST_KEY)
  endif()
  target_sources(${ARG_TARGET} PRIVATE ${LAUNCHCORE_ED25519_SOURCES})
  target_include_directories(${ARG_TARGET} PRIVATE "${LAUNCHCORE_MONOCYPHER_INCLUDE_DIR}")
  target_compile_definitions(${ARG_TARGET} PRIVATE LAUNCHCORE_SIGNING=1)
  launchcore_add_signing_public_keys(TARGET ${ARG_TARGET} KEYS ${ARG_KEYS} ${allow})
endfunction()

function(launchcore_report_no_sign what)
  message(WARNING
    "\n"
    "  ################################################################\n"
    "  #  LAUNCHCORE NO-SIGN BUILD: ${what}\n"
    "  #  The bootloader accepts ONLY UNSIGNED images, bundles and\n"
    "  #  provisioning records, and refuses signed ones. Bench boards\n"
    "  #  only: never fly a no-sign bootloader.\n"
    "  ################################################################\n")
endfunction()
