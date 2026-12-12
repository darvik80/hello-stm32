cmake_minimum_required(VERSION 3.21)

if(NOT CMAKE_TOOLCHAIN_FILE)
  message(FATAL_ERROR
    "Configure through CMakePresets.json or pass "
    "-DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake")
endif()

project(hello_stm32f4 LANGUAGES C CXX ASM)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

# Layout: this directory is one target of the repository (the STM32 firmware).
# Hardware-free sources shared with the host tests and the ESP32-C3 bridge live
# in ../../common/ (netlink protocol/codec) and src/net/net_if_select.h;
# ../../tests is a separate project with its own presets.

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

  # Compile-time log cutoff (0=Trace, 1=Debug, 2=Info, 3=Warn, 4=Crit).
  # In Release/MinSizeRel, Trace and Debug are compiled out unless overridden.
  if(DEFINED LOG_MIN_LEVEL AND NOT LOG_MIN_LEVEL STREQUAL "")
    target_compile_definitions(${name} PRIVATE LOG_MIN_LEVEL=${LOG_MIN_LEVEL})
  else()
    target_compile_definitions(${name} PRIVATE
      $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:LOG_MIN_LEVEL=2>
    )
  endif()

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
# Target: scmRTOS microkernel (two threads, ABI 4)
#
#   prio 0 net-driver - lwIP 2.2 raw API (NO_SYS=1), sole owner of USART3, the
#                       netlink UART to the ESP32-C3 L2 bridge, DHCP and DNS
#   prio 1 app-loop   - cooperative EventLoop hosting all dynamically loaded
#                       applets (http, site, store, coap, mqtt, iot) + UartLoader
#
# Zero application protocols (HTTP, CoAP, MQTT, IoT, cJSON) and zero baked-in
# applets live in hello_rtos. Kernel provides drivers, LittleFS, mbedTLS crypto,
# NetMux, ModuleLoader, EventLoop and the lwIP stack via KernelApi (ABI 4).
#------------------------------------------------------------------------------
add_executable(hello_rtos
  src/board/startup.c
  src/board/board.cpp
  src/board/flash_config.cpp
  src/board/device_secrets.cpp
  src/board/retarget.c
  src/main.cpp
  src/driver/uart.cpp
  src/storage/w25q16.cpp
  src/storage/sd_card.cpp
  src/storage/card_fs.cpp
  src/storage/lfs_volume.cpp
  src/storage/flash_fs.cpp
  src/net/net_link_uart.cpp
  src/net/net_link.cpp
  src/net/lwip_netifs.cpp
  src/net/lwip_net_driver.cpp
  src/lwip_port/lwip_port.cpp
  ${REPO_ROOT}/common/netlink/net_link_codec.cpp
  src/tls/mbedtls_port.cpp
  src/log.cpp
  src/kernel/event_loop.cpp
  src/kernel/module_loader.cpp
  src/kernel/boot_guard.cpp
  src/kernel/net_mux.cpp
  src/kernel/kernel_crypto.cpp
  src/kernel/kernel_runtime.cpp
  src/kernel/rtos.cpp
  src/kernel/rtos_port_cm4f.S
  src/service/led_service.cpp
)
configure_fw_target(hello_rtos)

#------------------------------------------------------------------------------
# Applets: relocatable programs that the firmware loads into applet RAM (the top of SRAM,
# ld/STM32F407VE.ld APPLET_RAM). They are not linked into hello_rtos. Every
# applets/<name>/<name>_applet.cpp is one applet; tools/build_applet.py builds each into
# build/apps/<name>.app, and tools/publish_apps.py stores them on the on-board flash under
# /flash/apps/. Target: `applets`.
#------------------------------------------------------------------------------
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(APPLET_IMAGE_DIR ${CMAKE_BINARY_DIR}/apps)
file(GLOB APPLET_MAIN_SOURCES CONFIGURE_DEPENDS ${REPO_ROOT}/applets/*/*_applet.cpp)
set(APPLET_IMAGES "")
foreach(_applet_src ${APPLET_MAIN_SOURCES})
  get_filename_component(_applet_dir ${_applet_src} DIRECTORY)
  get_filename_component(_applet_name ${_applet_dir} NAME)
  list(APPEND APPLET_IMAGES ${APPLET_IMAGE_DIR}/${_applet_name}.app)
endforeach()
file(GLOB_RECURSE APPLET_SOURCES CONFIGURE_DEPENDS ${REPO_ROOT}/applets/*)
add_custom_command(
  OUTPUT ${APPLET_IMAGES}
  COMMAND ${Python3_EXECUTABLE} ${REPO_ROOT}/tools/build_applet.py
          --cxx ${CMAKE_CXX_COMPILER}
          --out ${APPLET_IMAGE_DIR}
  DEPENDS ${REPO_ROOT}/tools/build_applet.py ${APPLET_SOURCES}
          ${CMAKE_CURRENT_SOURCE_DIR}/src/kernel/kernel_api.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/kernel/uart_loader.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/kernel/uart_loader.cpp
  COMMENT "Building applet images (build/apps/*.app)"
  VERBATIM
)
add_custom_target(applets DEPENDS ${APPLET_IMAGES})

# Zero applets are baked into hello_rtos: applets live on /flash/apps/ and can be
# uploaded over USART2 (tools/uart_upload.py) or HTTP store (tools/publish_apps.py).

#------------------------------------------------------------------------------
# mbedTLS 3.6 (third_party/mbedtls) for DTLS 1.2 PSK on CoAPS (:5684).
# Configuration: src/tls/mbedtls_config.h. Only the library sources that
# the PSK-only configuration uses are listed; the rest of the library is not
# built. Upstream: mbedtls-3.6.8 (Apache-2.0 OR GPL-2.0-or-later, see LICENSE).
#------------------------------------------------------------------------------
set(MBEDTLS_DIR ${REPO_ROOT}/third_party/mbedtls)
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
# lwIP 2.2.0 (third_party/lwip, BSD-3-Clause) with NO_SYS=1 and the raw API.
# Configuration: src/lwip_port/lwipopts.h; compiler glue: arch/cc.h.
# Only the modules the two-netif bridge needs are built: IPv4 + ARP + TCP + UDP
# + DHCP + DNS + ICMP, no sockets, netconn, PPP, IPv6, IGMP, autoip or reassembly.
#------------------------------------------------------------------------------
set(LWIP_DIR ${REPO_ROOT}/third_party/lwip)
set(LWIP_SOURCES
  ${LWIP_DIR}/src/core/init.c
  ${LWIP_DIR}/src/core/def.c
  ${LWIP_DIR}/src/core/dns.c
  ${LWIP_DIR}/src/core/inet_chksum.c
  ${LWIP_DIR}/src/core/ip.c
  ${LWIP_DIR}/src/core/mem.c
  ${LWIP_DIR}/src/core/memp.c
  ${LWIP_DIR}/src/core/netif.c
  ${LWIP_DIR}/src/core/pbuf.c
  ${LWIP_DIR}/src/core/raw.c
  ${LWIP_DIR}/src/core/stats.c
  ${LWIP_DIR}/src/core/sys.c
  ${LWIP_DIR}/src/core/tcp.c
  ${LWIP_DIR}/src/core/tcp_in.c
  ${LWIP_DIR}/src/core/tcp_out.c
  ${LWIP_DIR}/src/core/timeouts.c
  ${LWIP_DIR}/src/core/udp.c
  ${LWIP_DIR}/src/core/ipv4/dhcp.c
  ${LWIP_DIR}/src/core/ipv4/etharp.c
  ${LWIP_DIR}/src/core/ipv4/icmp.c
  ${LWIP_DIR}/src/core/ipv4/ip4.c
  ${LWIP_DIR}/src/core/ipv4/ip4_addr.c
  ${LWIP_DIR}/src/netif/ethernet.c
)
target_sources(hello_rtos PRIVATE ${LWIP_SOURCES})
target_include_directories(hello_rtos PRIVATE
  ${LWIP_DIR}/src/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src/lwip_port
)
set_source_files_properties(${LWIP_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter")

#------------------------------------------------------------------------------
# LittleFS 2.11.3 (third_party/littlefs, BSD-3-Clause) for the microSD filesystem.
# Built without malloc: every buffer is a member of storage/lfs_volume.h. Error and
# debug printing is compiled out, so the library needs no stdio.
#------------------------------------------------------------------------------
set(LFS_DIR ${REPO_ROOT}/third_party/littlefs)
target_sources(hello_rtos PRIVATE ${LFS_DIR}/lfs.c ${LFS_DIR}/lfs_util.c)
target_include_directories(hello_rtos PRIVATE ${LFS_DIR})
target_compile_definitions(hello_rtos PRIVATE
  LFS_NO_MALLOC LFS_NO_DEBUG LFS_NO_WARN LFS_NO_ERROR)
set_source_files_properties(${LFS_DIR}/lfs.c PROPERTIES COMPILE_OPTIONS -Wno-shadow)

# Project-level RTOS config headers (src/) plus the kernel/port headers.
target_include_directories(hello_rtos PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${REPO_ROOT}/common
  ${REPO_ROOT}/third_party/etl/include   # ETL replaces std; src/etl_profile.h is picked up first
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

foreach(_var IOT_COAP_DTLS IOT_TLS IOT_TOPIC_SHORT IOT_LOG_UPLOAD)
  set(${_var} "" CACHE STRING "Cogitor IoT ${_var}")
  if(${_var} STREQUAL "" AND NOT "$ENV{${_var}}" STREQUAL "")
    set(${_var} "$ENV{${_var}}")
  endif()
  if(NOT ${_var} STREQUAL "")
    target_compile_definitions(hello_rtos PRIVATE ${_var}_VALUE=${${_var}})
  endif()
endforeach()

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

  foreach(fw_target hello_rtos)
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
            -File "${REPO_ROOT}/tools/provision_secrets.ps1"
            -ValuesFile "${_prov_values}"
            -OpenOcd "${OPENOCD_EXECUTABLE}"
            -BoardArgs "${OPENOCD_BOARD_ARGS}"
            -OutBin "${CMAKE_BINARY_DIR}/secrets.bin"
    USES_TERMINAL
    COMMENT "Writing Wi-Fi/IoT credentials to device Flash (sector 7)"
    VERBATIM
  )
endif()
