cmake_minimum_required(VERSION 3.21)

if(NOT CMAKE_TOOLCHAIN_FILE)
  message(FATAL_ERROR
    "Configure through CMakePresets.json or pass "
    "-DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake")
endif()

project(hello_stm32f4 LANGUAGES C CXX ASM)

# Everything below cross-compiles for the board. The two firmware images keep
# fully separate source trees - src-bare/ for the bare-metal demo and src-rtos/
# for the RTOS demo - so no source file is compiled into both. The hardware-free
# sources in src-rtos/ (esp-at/esp_at.*, web/web_router.*,
# utils/rx_ring.h, utils/dma_rx_ring.h) are also built for the host as unit
# tests: tests/CMakeLists.txt is a separate project with its own presets.

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

set(LINKER_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/ld/STM32F407VE.ld)

if(NOT CMAKE_OBJCOPY)
  find_program(CMAKE_OBJCOPY arm-none-eabi-objcopy REQUIRED)
endif()
if(NOT CMAKE_SIZE)
  find_program(CMAKE_SIZE arm-none-eabi-size REQUIRED)
endif()

# Common setup shared by every firmware executable in this project:
# ELF suffix, CMSIS/board includes, chip defines, warnings, link script and
# the .hex/.bin/size post-build step.
function(configure_fw_target name)
  set_target_properties(${name} PROPERTIES SUFFIX ".elf")

  target_include_directories(${name} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/cmsis
  )

  # HSE_VALUE: 8 MHz crystal on the STM32F4xx board.
  target_compile_definitions(${name} PRIVATE
    STM32F4XX
    HSE_VALUE=8000000U
  )

  target_compile_options(${name} PRIVATE
    -Wall
    -Wextra
    -Wshadow
    -ffunction-sections
    -fdata-sections
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-register>
    $<$<CONFIG:Debug>:-Og>
    $<$<CONFIG:Debug>:-g3>
    $<$<CONFIG:Release>:-O2>
    $<$<CONFIG:Release>:-g>
  )

  target_link_options(${name} PRIVATE
    -T${LINKER_SCRIPT}
    -nostartfiles
    -Wl,--gc-sections
    -Wl,--print-memory-usage
    -Wl,-Map=${CMAKE_BINARY_DIR}/${name}.map
    -specs=nano.specs
    -specs=nosys.specs
  )

  add_custom_command(TARGET ${name} POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O ihex
            $<TARGET_FILE:${name}>
            $<TARGET_FILE_DIR:${name}>/${name}.hex
    COMMAND ${CMAKE_OBJCOPY} -O binary
            $<TARGET_FILE:${name}>
            $<TARGET_FILE_DIR:${name}>/${name}.bin
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${name}>
    COMMENT "Generating ${name}.hex and ${name}.bin"
    VERBATIM
  )
endfunction()

#------------------------------------------------------------------------------
# Target 1: bare-metal "Hello, world!" (no RTOS)
#------------------------------------------------------------------------------
add_executable(hello_stm32f4
  src-bare/startup.c
  src-bare/main.cpp
  src-bare/board.cpp
  src-bare/retarget.c
)
target_include_directories(hello_stm32f4 PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src-bare
)
configure_fw_target(hello_stm32f4)

#------------------------------------------------------------------------------
# Target 2: scmRTOS firmware (five cooperating processes)
#
#   pr0 tick-500ms - OS::sleep(500), signals the heartbeat process
#   pr1 heartbeat  - BlinkService on PD12, driven by the tick event
#   pr2 esp-driver - EspAtDriver, the only owner of USART3 (esp-at/esp_at_driver.*)
#   pr3 http       - opens EspAtHttpTransport, then runs the http applet (src-applet/http)
#   pr4 iot        - IoT client (MQTT or CoAP/DTLS) over the same driver
#   Layers: driver/uart.* + driver/pin.h (registers), esp-at/esp_uart.* (USART3),
#   esp-at/esp_at.* (hardware-free AT codec), web/web_router.* (hardware-free routing),
#   service/ (LEDs), board/ (BSP: startup, clocks, console retarget), log.* (console)
#
# Kernel + Cortex-M4F GCC port are vendored under third_party/scmrtos.
# This target's BSP and driver code live under src-rtos/, not in src-bare/:
# the RTOS owns SysTick and has no delay_ms()/led_toggle().
#------------------------------------------------------------------------------
set(SCMRTOS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/scmrtos)

add_executable(hello_rtos
  src-rtos/board/startup.c
  src-rtos/board/board.cpp
  src-rtos/board/flash_config.cpp
  src-rtos/board/device_secrets.cpp
  src-rtos/board/retarget.c
  src-rtos/main.cpp
  src-rtos/driver/uart.cpp
  src-rtos/storage/w25q16.cpp
  src-rtos/storage/sd_card.cpp
  src-rtos/storage/card_fs.cpp
  src-rtos/storage/lfs_volume.cpp
  src-rtos/storage/flash_fs.cpp
  src-rtos/applet/applet_host.cpp
  src-rtos/applet/applet_loader.cpp
  src-rtos/esp-at/esp_at.cpp
  src-rtos/esp-at/esp_at_driver.cpp
  src-rtos/esp-at/esp_at_ipd.cpp
  src-rtos/esp-at/esp_at_stream.cpp
  src-rtos/esp-at/esp_uart.cpp
  src-rtos/mqtt/mqtt_codec.cpp
  src-rtos/mqtt/mqtt_frame.cpp
  src-rtos/mqtt/mqtt_client.cpp
  src-rtos/coap/coap_codec.cpp
  src-rtos/coap/coap_client.cpp
  src-rtos/tls/dtls_psk_stream.cpp
  src-rtos/tls/mbedtls_port.cpp
  src-rtos/iot/iot_json.cpp
  src-rtos/iot/iot_rpc.cpp
  src-rtos/iot/iot_client.cpp
  src-rtos/iot/iot_coap_client.cpp
  src-rtos/iot/iot_device_info.cpp
  src-rtos/iot/iot_log_sink.cpp
  src-rtos/iot/iot_metrics.cpp
  src-rtos/iot/iot_ntp.cpp
  src-rtos/log.cpp
  src-rtos/service/led_service.cpp
  src-rtos/service/blink_service.cpp
  ${SCMRTOS_DIR}/core/os_kernel.cpp
  ${SCMRTOS_DIR}/core/os_services.cpp
  ${SCMRTOS_DIR}/core/usrlib.cpp
  ${SCMRTOS_DIR}/port/cortex/mx-gcc/os_target.cpp
  ${SCMRTOS_DIR}/port/cortex/mx-gcc/os_target_asm.S
)
configure_fw_target(hello_rtos)

#------------------------------------------------------------------------------
# Applets: relocatable programs that the firmware loads into applet RAM (the top of SRAM,
# ld/STM32F407VE.ld APPLET_RAM). They are not linked into hello_rtos. Every
# src-applet/<name>/<name>_applet.cpp is one applet; tools/build_applet.py builds each into
# build/apps/<name>.app, and tools/publish_apps.py stores them on the on-board flash under
# /flash/apps/. Target: `applets`.
#------------------------------------------------------------------------------
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(APPLET_IMAGE_DIR ${CMAKE_BINARY_DIR}/apps)
file(GLOB APPLET_MAIN_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src-applet/*/*_applet.cpp)
set(APPLET_IMAGES "")
foreach(_applet_src ${APPLET_MAIN_SOURCES})
  get_filename_component(_applet_dir ${_applet_src} DIRECTORY)
  get_filename_component(_applet_name ${_applet_dir} NAME)
  list(APPEND APPLET_IMAGES ${APPLET_IMAGE_DIR}/${_applet_name}.app)
endforeach()
file(GLOB_RECURSE APPLET_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src-applet/*)
add_custom_command(
  OUTPUT ${APPLET_IMAGES}
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/build_applet.py
          --cxx ${CMAKE_CXX_COMPILER}
          --out ${APPLET_IMAGE_DIR}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/build_applet.py ${APPLET_SOURCES}
          ${CMAKE_CURRENT_SOURCE_DIR}/src-rtos/applet/applet_abi.h
  COMMENT "Building applet images (build/apps/*.app)"
  VERBATIM
)
add_custom_target(applets DEPENDS ${APPLET_IMAGES})

# The firmware carries copies of http.app and store.app (applet/builtin_apps.S): the
# bootstrap that lets a blank board serve HTTP and receive images. Both are built before
# hello_rtos links.
set_source_files_properties(src-rtos/applet/builtin_apps.S PROPERTIES
  COMPILE_DEFINITIONS "BUILTIN_STORE_APP=\"${APPLET_IMAGE_DIR}/store.app\";BUILTIN_HTTP_APP=\"${APPLET_IMAGE_DIR}/http.app\""
  OBJECT_DEPENDS "${APPLET_IMAGE_DIR}/store.app;${APPLET_IMAGE_DIR}/http.app"
)
target_sources(hello_rtos PRIVATE src-rtos/applet/builtin_apps.S)
add_dependencies(hello_rtos applets)

#------------------------------------------------------------------------------
# mbedTLS 3.6 (third_party/mbedtls) for DTLS 1.2 PSK on CoAPS (:5684).
# Configuration: src-rtos/tls/mbedtls_config.h. Only the library sources that
# the PSK-only configuration uses are listed; the rest of the library is not
# built. Upstream: mbedtls-3.6.8 (Apache-2.0 OR GPL-2.0-or-later, see LICENSE).
#------------------------------------------------------------------------------
set(MBEDTLS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls)
set(MBEDTLS_SOURCES
  ${MBEDTLS_DIR}/library/aes.c
  ${MBEDTLS_DIR}/library/ccm.c
  ${MBEDTLS_DIR}/library/cipher.c
  ${MBEDTLS_DIR}/library/cipher_wrap.c
  ${MBEDTLS_DIR}/library/constant_time.c
  ${MBEDTLS_DIR}/library/ctr_drbg.c
  ${MBEDTLS_DIR}/library/entropy.c
  ${MBEDTLS_DIR}/library/entropy_poll.c
  ${MBEDTLS_DIR}/library/error.c
  ${MBEDTLS_DIR}/library/md.c
  ${MBEDTLS_DIR}/library/memory_buffer_alloc.c
  ${MBEDTLS_DIR}/library/oid.c
  ${MBEDTLS_DIR}/library/platform.c
  ${MBEDTLS_DIR}/library/platform_util.c
  ${MBEDTLS_DIR}/library/sha256.c
  ${MBEDTLS_DIR}/library/ssl_ciphersuites.c
  ${MBEDTLS_DIR}/library/ssl_client.c
  ${MBEDTLS_DIR}/library/ssl_msg.c
  ${MBEDTLS_DIR}/library/ssl_tls.c
  ${MBEDTLS_DIR}/library/ssl_tls12_client.c
  ${MBEDTLS_DIR}/library/ssl_tls12_server.c
)
target_sources(hello_rtos PRIVATE ${MBEDTLS_SOURCES})
target_include_directories(hello_rtos PRIVATE
  ${MBEDTLS_DIR}/include
  ${MBEDTLS_DIR}/library
)
target_compile_definitions(hello_rtos PRIVATE MBEDTLS_CONFIG_FILE="tls/mbedtls_config.h")

#------------------------------------------------------------------------------
# LittleFS 2.11.3 (third_party/littlefs, BSD-3-Clause) for the microSD filesystem.
# Built without malloc: every buffer is a member of storage/lfs_volume.h. Error and
# debug printing is compiled out, so the library needs no stdio.
#------------------------------------------------------------------------------
set(LFS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/littlefs)
target_sources(hello_rtos PRIVATE ${LFS_DIR}/lfs.c ${LFS_DIR}/lfs_util.c)
target_include_directories(hello_rtos PRIVATE ${LFS_DIR})
target_compile_definitions(hello_rtos PRIVATE
  LFS_NO_MALLOC LFS_NO_DEBUG LFS_NO_WARN LFS_NO_ERROR)
set_source_files_properties(${LFS_DIR}/lfs.c PROPERTIES COMPILE_OPTIONS -Wno-shadow)

# cJSON 1.7.18 (third_party/cjson, MIT)
set(CJSON_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cjson)
target_sources(hello_rtos PRIVATE ${CJSON_DIR}/cJSON.c)
target_include_directories(hello_rtos PRIVATE ${CJSON_DIR})
set_source_files_properties(${CJSON_DIR}/cJSON.c PROPERTIES COMPILE_OPTIONS -Wno-shadow)

# Project-level RTOS config headers (src-rtos) plus the kernel/port headers.
target_include_directories(hello_rtos PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src-rtos
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/etl/include   # ETL replaces std; src-rtos/etl_profile.h is picked up first
  ${SCMRTOS_DIR}/core
  ${SCMRTOS_DIR}/port/cortex/mx-gcc
)

# The global OS objects (processes, event flags, mutex, kernel) have C++ static
# constructors, so this image gets a .init_array table. The linker script keeps
# it in FLASH, but its write flag makes ld mark that LOAD segment RWE and warn.
# That is benign on Cortex-M (no MMU/NX; flash is not writable at runtime), so
# silence just this warning for the RTOS image.
target_link_options(hello_rtos PRIVATE -Wl,--no-warn-rwx-segments)

#------------------------------------------------------------------------------
#------------------------------------------------------------------------------
# Wi-Fi and Cogitor IoT credentials (hello_rtos only).
#
# They are NOT compiled into the firmware. The image carries none; the values
# are written to the device's Flash credentials block by the provision_secrets
# target (tools/provision_secrets.ps1), after the image is flashed.
# Supply them like the toolchain paths, via CMakeUserPresets.json environment,
# .env (CLion) or -D. The cache keeps them only in the local build directory.
#------------------------------------------------------------------------------
set(WIFI_SSID "" CACHE STRING "Wi-Fi access point SSID (provision_secrets)")
set(WIFI_PASS "" CACHE STRING "Wi-Fi access point password (provision_secrets)")
if(WIFI_SSID STREQUAL "" AND NOT "$ENV{WIFI_SSID}" STREQUAL "")
  set(WIFI_SSID "$ENV{WIFI_SSID}")
endif()
if(WIFI_PASS STREQUAL "" AND NOT "$ENV{WIFI_PASS}" STREQUAL "")
  set(WIFI_PASS "$ENV{WIFI_PASS}")
endif()

foreach(_var IOT_HOST IOT_PRODUCT IOT_DEVICE IOT_TOKEN)
  set(${_var} "" CACHE STRING "Cogitor IoT ${_var} (provision_secrets)")
  if(${_var} STREQUAL "" AND NOT "$ENV{${_var}}" STREQUAL "")
    set(${_var} "$ENV{${_var}}")
  endif()
endforeach()

foreach(_var IOT_PORT IOT_COAP_PORT IOT_COAP_DTLS IOT_TLS IOT_TOPIC_SHORT IOT_LOG_UPLOAD)
  set(${_var} "" CACHE STRING "Cogitor IoT ${_var}")
  if(${_var} STREQUAL "" AND NOT "$ENV{${_var}}" STREQUAL "")
    set(${_var} "$ENV{${_var}}")
  endif()
  if(NOT ${_var} STREQUAL "")
    target_compile_definitions(hello_rtos PRIVATE ${_var}_VALUE=${${_var}})
  endif()
endforeach()

set(IOT_TRANSPORT "" CACHE STRING "Cogitor IoT transport: MQTT (1) or COAP (2)")
if(IOT_TRANSPORT STREQUAL "" AND NOT "$ENV{IOT_TRANSPORT}" STREQUAL "")
  set(IOT_TRANSPORT "$ENV{IOT_TRANSPORT}")
endif()
if(IOT_TRANSPORT STREQUAL "COAP" OR IOT_TRANSPORT STREQUAL "coap" OR IOT_TRANSPORT STREQUAL "2")
  target_compile_definitions(hello_rtos PRIVATE IOT_TRANSPORT=2)
elseif(IOT_TRANSPORT STREQUAL "MQTT" OR IOT_TRANSPORT STREQUAL "mqtt" OR IOT_TRANSPORT STREQUAL "1")
  target_compile_definitions(hello_rtos PRIVATE IOT_TRANSPORT=1)
endif()

# Shared secret for HTTP PUT /fs/<path> (microSD upload, tools/upload.py). Empty disables
# uploads. Unlike the Wi-Fi/IoT values it is compiled into the image: anyone holding the
# .bin can read it. Use a random alphanumeric string, not a password you reuse elsewhere.
set(UPLOAD_TOKEN "" CACHE STRING "HTTP PUT /fs upload token (empty disables uploads)")
if(UPLOAD_TOKEN STREQUAL "" AND NOT "$ENV{UPLOAD_TOKEN}" STREQUAL "")
  set(UPLOAD_TOKEN "$ENV{UPLOAD_TOKEN}")
endif()
target_compile_definitions(hello_rtos PRIVATE "WEB_UPLOAD_TOKEN=\"${UPLOAD_TOKEN}\"")

#------------------------------------------------------------------------------
# Optional "build + flash" targets via OpenOCD.
#
# Selecting e.g. `flash_hello_rtos` and building it first rebuilds that image
# (DEPENDS), then programs the board over SWD and resets it. Works the same from
# CLion (target dropdown -> Build) and from the console:
#   cmake --build build/debug --target flash_hello_rtos
#
# OPENOCD_PATH (from -D or the environment, e.g. a CLion .env) may be EITHER the
# openocd executable itself OR a directory to search (its bin/ is checked too);
# with neither set we fall back to `openocd` on PATH. No machine-specific path
# is hardcoded. If OpenOCD is not found the flash_* targets are not created.
#------------------------------------------------------------------------------
set(_openocd_hints "")
set(_openocd_direct "")
foreach(_h ${OPENOCD_PATH} "$ENV{OPENOCD_PATH}")
  if(NOT _h)
    continue()
  endif()
  file(TO_CMAKE_PATH "${_h}" _h)   # normalize backslashes from a Windows .env
  list(APPEND _openocd_hints "${_h}")
  # A hint pointing straight at an existing file is the executable itself.
  if(NOT _openocd_direct AND EXISTS "${_h}" AND NOT IS_DIRECTORY "${_h}")
    set(_openocd_direct "${_h}")
  endif()
endforeach()

if(_openocd_direct)
  set(OPENOCD_EXECUTABLE "${_openocd_direct}")
else()
  find_program(OPENOCD_EXECUTABLE
    NAMES openocd
    HINTS ${_openocd_hints}
    PATH_SUFFIXES bin
  )
endif()

if(OPENOCD_EXECUTABLE)
  message(STATUS "OpenOCD: ${OPENOCD_EXECUTABLE} (flash_* targets enabled)")

  # ST-Link over SWD + STM32F4x target. Override with -DOPENOCD_BOARD_ARGS=...
  # (semicolon-separated list) for a different probe/board.
  set(OPENOCD_BOARD_ARGS "-f;interface/stlink.cfg;-f;target/stm32f4x.cfg"
      CACHE STRING "OpenOCD interface/target arguments used by flash_* targets")

  foreach(fw_target hello_stm32f4 hello_rtos)
    add_custom_target(flash_${fw_target}
      COMMAND ${OPENOCD_EXECUTABLE} ${OPENOCD_BOARD_ARGS}
              -c "program $<TARGET_FILE:${fw_target}> verify reset exit"
      DEPENDS ${fw_target}
      USES_TERMINAL
      COMMENT "Flashing ${fw_target} via OpenOCD"
      VERBATIM
    )
  endforeach()
else()
  message(STATUS
    "OpenOCD not found - flash_* targets disabled. "
    "Set -DOPENOCD_PATH=<dir containing bin/openocd> or put openocd on PATH.")
endif()

#------------------------------------------------------------------------------
# provision_secrets: writes the Wi-Fi/IoT credentials block to device Flash
# (Sector 7, 0x08060000) with OpenOCD. Run after flash_hello_rtos.
# Values are written at configure time to build/.../provision_secrets.env and
# read by the script, so they never appear on a command line (ninja echoes
# failing command lines). Only defined when OpenOCD is available.
#------------------------------------------------------------------------------
if(OPENOCD_EXECUTABLE)
  set(_prov_values "${CMAKE_BINARY_DIR}/provision_secrets.env")
  file(WRITE "${_prov_values}"
    "PROV_WIFI_SSID=${WIFI_SSID}\n"
    "PROV_WIFI_PASS=${WIFI_PASS}\n"
    "PROV_IOT_HOST=${IOT_HOST}\n"
    "PROV_IOT_PRODUCT=${IOT_PRODUCT}\n"
    "PROV_IOT_DEVICE=${IOT_DEVICE}\n"
    "PROV_IOT_TOKEN=${IOT_TOKEN}\n")

  add_custom_target(provision_secrets
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/provision_secrets.ps1"
            -ValuesFile "${_prov_values}"
            -OpenOcd "${OPENOCD_EXECUTABLE}"
            -BoardArgs "${OPENOCD_BOARD_ARGS}"
            -OutBin "${CMAKE_BINARY_DIR}/secrets.bin"
    USES_TERMINAL
    COMMENT "Writing Wi-Fi/IoT credentials to device Flash (sector 7)"
    VERBATIM
  )
endif()
