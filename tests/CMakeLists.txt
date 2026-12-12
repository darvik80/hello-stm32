cmake_minimum_required(VERSION 3.21)
project(hello_stm32_host_tests LANGUAGES C CXX)

#------------------------------------------------------------------------------
# Host unit tests for the hardware-free part of the firmware.
#
# This is a separate CMake project on purpose: it is built by the machine's own
# compiler, never by arm-none-eabi, and it flashes nothing. The firmware sources
# are compiled verbatim; only the RTOS (os_shim/) and the console (log_stub.cpp)
# are replaced. The host compiler and build tool are supplied out of band, like
# the cross toolchain, through CMakeUserPresets.json (ignored by git). From the
# tests directory:
#
#   cmake --preset host-local && cmake --build --preset host-local && ctest --preset host-local
#
# doctest is vendored under third_party/doctest, so no download happens here.
# ETL is vendored under third_party/etl and is header-only.
#------------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

enable_testing()

get_filename_component(FIRMWARE_ROOT ${CMAKE_CURRENT_SOURCE_DIR} DIRECTORY)

add_library(doctest INTERFACE)
target_include_directories(doctest INTERFACE ${FIRMWARE_ROOT}/third_party/doctest)

add_executable(host_tests
  test_main.cpp
  log_stub.cpp
  rx_ring_test.cpp
  dma_rx_ring_test.cpp
  web_router_test.cpp
  mqtt_codec_test.cpp
  mqtt_client_test.cpp
  iot_client_test.cpp
  coap_test.cpp
  lfs_volume_test.cpp
  applet_format_test.cpp
  applet_arena_test.cpp
  applet_link_test.cpp
  mod_http.cpp
  mod_site.cpp
  mod_store.cpp
  mod_coap.cpp
  mod_mqtt.cpp
  mod_iot.cpp
  mod_rpc.cpp
  applet_v4_web_test.cpp
  applet_v4_iot_test.cpp
  applet_v4_rpc_test.cpp
  kernel_event_loop_test.cpp
  kernel_module_loader_test.cpp
  kernel_uart_loader_test.cpp
  kernel_boot_policy_test.cpp
  kernel_net_test.cpp
  net_link_codec_test.cpp
  net_if_select_test.cpp
  dns_resolve_policy_test.cpp
  ${FIRMWARE_ROOT}/third_party/littlefs/lfs.c
  ${FIRMWARE_ROOT}/third_party/littlefs/lfs_util.c
  ${FIRMWARE_ROOT}/third_party/cjson/cJSON.c
  ${FIRMWARE_ROOT}/targets/stm32/src/storage/lfs_volume.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/kernel/event_loop.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/kernel/module_loader.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/kernel/uart_loader.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/kernel/net_mux.cpp
  ${FIRMWARE_ROOT}/common/netlink/net_link_codec.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/web/web_router.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/web/assets/not_found_page.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/mqtt/mqtt_codec.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/mqtt/mqtt_frame.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/mqtt/mqtt_client.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/coap/coap_codec.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/coap/coap_client.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/iot/iot_json.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/iot/iot_rpc.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/iot/iot_client.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/iot/iot_coap_client.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/iot/iot_device_info.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/iot/iot_log_sink.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/iot/iot_metrics.cpp
  ${FIRMWARE_ROOT}/targets/stm32/src/iot/iot_ntp.cpp
)

target_include_directories(host_tests PRIVATE
  ${FIRMWARE_ROOT}/targets/stm32/src      # firmware headers exactly as the cross build sees them
  ${FIRMWARE_ROOT}/common                # shared netlink protocol and codec
  ${FIRMWARE_ROOT}/applets                # applet sources, compiled into the applet tests
  ${CMAKE_CURRENT_SOURCE_DIR}            # log_stub.h, applet_fake_host.h
  ${CMAKE_CURRENT_SOURCE_DIR}/os_shim
  ${FIRMWARE_ROOT}/third_party/etl/include
  ${FIRMWARE_ROOT}/third_party/littlefs  # lfs.h, as the firmware build sees it
  ${FIRMWARE_ROOT}/third_party/cjson     # cJSON.h
)

# LittleFS is built the same way as in the firmware: no malloc, no debug output.
target_compile_definitions(host_tests PRIVATE LFS_NO_MALLOC LFS_NO_DEBUG LFS_NO_WARN LFS_NO_ERROR)
set_source_files_properties(${FIRMWARE_ROOT}/third_party/littlefs/lfs.c PROPERTIES COMPILE_OPTIONS -Wno-shadow)

# Keep ETL's runtime checks in the host build (the firmware strips them, see targets/stm32/src/etl_profile.h).
# The host test binary also links the hosted C++ library, so ETL must use the compiler's
# std::initializer_list instead of defining its own in namespace std (that would clash).
target_compile_definitions(host_tests PRIVATE ETL_PROFILE_KEEP_CHECKS ETL_FORCE_STD_INITIALIZER_LIST)

target_link_libraries(host_tests PRIVATE doctest)

target_compile_options(host_tests PRIVATE -Wall -Wextra -Wshadow -O1)

add_test(NAME host_tests COMMAND host_tests)
