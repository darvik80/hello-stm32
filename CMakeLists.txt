cmake_minimum_required(VERSION 3.21)

#------------------------------------------------------------------------------
# Repository-wide build entry.
#
# The repository holds three builds that cannot share one CMake tree: the STM32
# firmware needs arm-none-eabi, the host tests need the machine compiler, and
# the ESP32-C3 bridge is an ESP-IDF project. This project orchestrates them:
# each sub-build keeps its own CMakeLists.txt and presets, and the targets here
# drive them from the repository root.
#
#   cmake --preset default
#   cmake --build --preset default            # firmware + host tests + bridge
#
#   cmake --build build --target firmware     # STM32 only
#   cmake --build build --target stm32-flash  # firmware + SWD flash
#   cmake --build build --target stm32-provision  # Wi-Fi/IoT block to Flash
#   cmake --build build --target host-tests   # host tests build
#   cmake --build build --target host-test-run
#   cmake --build build --target esp32c3      # requires ESP-IDF (see below)
#
# Sub-builds are configured on every invocation so that preset and credential
# changes (CMakeUserPresets.json, .env) are picked up without a manual clean.
#------------------------------------------------------------------------------

project(hello_stm32f4 LANGUAGES NONE)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}" ABSOLUTE)

option(BUILD_FIRMWARE "Build the STM32 firmware and all applets" ON)
option(BUILD_HOST_TESTS "Build the host unit tests" ON)
option(BUILD_ESP32C3 "Build the ESP32-C3 bridge when ESP-IDF is available" ON)

set(STM32_PRESET stm32-debug CACHE STRING
    "Configure and build preset in targets/stm32")

# The toolchain, OpenOCD and provisioning secrets live in the per-machine
# targets/stm32/CMakeUserPresets.json, as the environment of a preset that
# inherits the project one. Configure through that preset so the sub-build sees
# the environment; build with STM32_PRESET, which shares its binary directory.
set(_stm32_configure_preset "${STM32_PRESET}")
set(_stm32_user_presets "${REPO_ROOT}/targets/stm32/CMakeUserPresets.json")
if(EXISTS "${_stm32_user_presets}")
  file(READ "${_stm32_user_presets}" _stm32_user_json)
  string(JSON _stm32_user_count ERROR_VARIABLE _stm32_json_err
         LENGTH "${_stm32_user_json}" configurePresets)
  if(NOT _stm32_json_err AND _stm32_user_count GREATER 0)
    math(EXPR _stm32_user_last "${_stm32_user_count} - 1")
    foreach(_i RANGE 0 ${_stm32_user_last})
      string(JSON _preset_name
             GET "${_stm32_user_json}" configurePresets ${_i} name)
      string(JSON _preset_inherits ERROR_VARIABLE _preset_inherits_err
             GET "${_stm32_user_json}" configurePresets ${_i} inherits)
      if(NOT _preset_inherits_err AND _preset_inherits STREQUAL STM32_PRESET)
        set(_stm32_configure_preset "${_preset_name}")
      endif()
    endforeach()
  endif()
endif()

# The host compiler and ninja live in the per-machine tests/CMakeUserPresets.json
# (ignored by git); prefer its host-local preset when it exists.
if(NOT DEFINED HOST_TEST_PRESET OR HOST_TEST_PRESET STREQUAL "")
  set(_host_preset host)
  if(EXISTS "${REPO_ROOT}/tests/CMakeUserPresets.json")
    file(READ "${REPO_ROOT}/tests/CMakeUserPresets.json" _host_user_presets)
    if(_host_user_presets MATCHES "\"host-local\"")
      set(_host_preset host-local)
    endif()
  endif()
  set(HOST_TEST_PRESET "${_host_preset}" CACHE STRING
      "Configure, build and test preset in tests/")
endif()
message(STATUS "Sub-build presets: stm32 configure=${_stm32_configure_preset} build=${STM32_PRESET} tests=${HOST_TEST_PRESET}")

# Pass the ninja CMake found for this project down to the sub-builds, whose
# presets neither pin a path nor rely on ninja being on PATH.
set(_make_program_args "")
if(CMAKE_MAKE_PROGRAM)
  set(_make_program_args "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}")
endif()

#------------------------------------------------------------------------------
# STM32 firmware and applets (targets/stm32)
#------------------------------------------------------------------------------
if(BUILD_FIRMWARE)
  add_custom_target(firmware
    COMMAND ${CMAKE_COMMAND} --preset ${_stm32_configure_preset} ${_make_program_args}
    COMMAND ${CMAKE_COMMAND} --build --preset ${STM32_PRESET}
            --target hello_rtos applets
    WORKING_DIRECTORY "${REPO_ROOT}/targets/stm32"
    USES_TERMINAL
    COMMENT "STM32 firmware and applets (configure ${_stm32_configure_preset}, build ${STM32_PRESET})"
    VERBATIM
  )

  # Flash targets exist only when OpenOCD was found at configure time, so these
  # wrappers configure first and then build the sub-project target. Flashing
  # itself still needs an explicit command from the user.
  add_custom_target(stm32-flash
    COMMAND ${CMAKE_COMMAND} --preset ${_stm32_configure_preset} ${_make_program_args}
    COMMAND ${CMAKE_COMMAND} --build --preset ${STM32_PRESET}
            --target flash_hello_rtos
    WORKING_DIRECTORY "${REPO_ROOT}/targets/stm32"
    USES_TERMINAL
    COMMENT "STM32 firmware and SWD flash (OpenOCD)"
    VERBATIM
  )

  add_custom_target(stm32-provision
    COMMAND ${CMAKE_COMMAND} --preset ${_stm32_configure_preset} ${_make_program_args}
    COMMAND ${CMAKE_COMMAND} --build --preset ${STM32_PRESET}
            --target provision_secrets
    WORKING_DIRECTORY "${REPO_ROOT}/targets/stm32"
    USES_TERMINAL
    COMMENT "Wi-Fi/IoT credentials to device Flash (OpenOCD)"
    VERBATIM
  )
endif()

#------------------------------------------------------------------------------
# Host unit tests (tests/)
#------------------------------------------------------------------------------
if(BUILD_HOST_TESTS)
  add_custom_target(host-tests
    COMMAND ${CMAKE_COMMAND} --preset ${HOST_TEST_PRESET} ${_make_program_args}
    COMMAND ${CMAKE_COMMAND} --build --preset ${HOST_TEST_PRESET}
    WORKING_DIRECTORY "${REPO_ROOT}/tests"
    USES_TERMINAL
    COMMENT "Host unit tests (preset ${HOST_TEST_PRESET})"
    VERBATIM
  )

  add_custom_target(host-test-run
    COMMAND ${CMAKE_CTEST_COMMAND} --preset ${HOST_TEST_PRESET}
    WORKING_DIRECTORY "${REPO_ROOT}/tests"
    USES_TERMINAL
    COMMENT "Running host unit tests (preset ${HOST_TEST_PRESET})"
    VERBATIM
  )
  add_dependencies(host-test-run host-tests)

  enable_testing()
  add_test(NAME host-tests
    COMMAND ${CMAKE_CTEST_COMMAND} --preset ${HOST_TEST_PRESET}
    WORKING_DIRECTORY "${REPO_ROOT}/tests"
  )
endif()

#------------------------------------------------------------------------------
# ESP32-C3 bridge (targets/esp32c3)
#
# ESP-IDF is located through IDF_PATH (cache variable or environment). Its
# export script supplies the toolchain and Python environment; idf.py then
# builds the project in its own build tree. Without ESP-IDF the target is
# skipped and the rest of the repository still builds.
#------------------------------------------------------------------------------
if(BUILD_ESP32C3)
  set(IDF_PATH "" CACHE PATH
      "ESP-IDF root directory (defaults to the IDF_PATH environment variable)")
  set(IDF_PORT "" CACHE STRING
      "Serial port for esp32c3-flash, e.g. COM6")

  set(_idf_root "$ENV{IDF_PATH}")
  if(IDF_PATH)
    set(_idf_root "${IDF_PATH}")
  endif()

  if(WIN32)
    set(_idf_export "${_idf_root}/export.bat")
  else()
    set(_idf_export "${_idf_root}/export.sh")
  endif()

  if(_idf_root AND EXISTS "${_idf_export}")
    message(STATUS "ESP-IDF: ${_idf_root}")

    # Batch/shell wrappers hide the export step: the rest of the command line
    # stays a plain idf.py call with the repository's forward-slash paths.
    function(write_idf_script name idf_args)
      if(WIN32)
        set(_script "${CMAKE_BINARY_DIR}/${name}.bat")
        file(WRITE "${_script}"
"@echo off
rem Generated by CMake for the repository build targets; do not edit.
set MSYSTEM=
call \"${_idf_export}\" >nul 2>&1
if errorlevel 1 exit /b 1
idf.py -C \"${REPO_ROOT}/targets/esp32c3\" ${idf_args}
")
      else()
        set(_script "${CMAKE_BINARY_DIR}/${name}.sh")
        file(WRITE "${_script}"
"#!/usr/bin/env bash
# Generated by CMake for the repository build targets; do not edit.
set -e
. \"${_idf_export}\" >/dev/null 2>&1
idf.py -C \"${REPO_ROOT}/targets/esp32c3\" ${idf_args}
")
        file(CHMOD "${_script}" PERMISSIONS
             OWNER_READ OWNER_WRITE OWNER_EXECUTE
             GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
      endif()
      set(${name}_SCRIPT "${_script}" PARENT_SCOPE)
    endfunction()

    write_idf_script(idf-build "build")
    if(WIN32)
      add_custom_target(esp32c3
        COMMAND cmd /c "${idf-build_SCRIPT}"
        USES_TERMINAL
        COMMENT "ESP32-C3 bridge (idf.py build)"
        VERBATIM
      )
    else()
      add_custom_target(esp32c3
        COMMAND "${idf-build_SCRIPT}"
        USES_TERMINAL
        COMMENT "ESP32-C3 bridge (idf.py build)"
        VERBATIM
      )
    endif()

    if(IDF_PORT)
      write_idf_script(idf-flash "-p ${IDF_PORT} flash")
      if(WIN32)
        add_custom_target(esp32c3-flash
          COMMAND cmd /c "${idf-flash_SCRIPT}"
          USES_TERMINAL
          COMMENT "Flashing ESP32-C3 on ${IDF_PORT}"
          VERBATIM
        )
      else()
        add_custom_target(esp32c3-flash
          COMMAND "${idf-flash_SCRIPT}"
          USES_TERMINAL
          COMMENT "Flashing ESP32-C3 on ${IDF_PORT}"
          VERBATIM
        )
      endif()
    else()
      message(STATUS "IDF_PORT not set - esp32c3-flash target disabled "
                     "(pass -DIDF_PORT=<port>)")
    endif()
  else()
    message(STATUS "ESP-IDF not found - esp32c3 targets disabled. "
                   "Set -DIDF_PATH=<esp-idf root> or the IDF_PATH environment variable.")
  endif()
endif()

#------------------------------------------------------------------------------
# Default build: everything that is enabled.
#------------------------------------------------------------------------------
add_custom_target(everything ALL
  COMMENT "Building every repository target"
)
foreach(_t firmware host-tests esp32c3)
  if(TARGET ${_t})
    add_dependencies(everything ${_t})
  endif()
endforeach()
