# Cross-compilation toolchain for STM32F4 (Cortex-M4F) with Arm GNU Toolchain.
#
# Toolchain location, in order of precedence:
#   1. -DARM_GNU_TOOLCHAIN_PATH=<dir> (or a cache variable of the same name)
#   2. environment variable ARM_GNU_TOOLCHAIN_PATH
#   3. arm-none-eabi-gcc already present in PATH
#
# Example: -DARM_GNU_TOOLCHAIN_PATH=D:/tools/arm-gnu-toolchain

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR arm)

# Do not try to link during compiler checks on a bare-metal target.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# Forward ARM_GNU_TOOLCHAIN_PATH into CMake's internal try_compile projects
# (compiler/ABI detection). Without this, a value given only as
# -DARM_GNU_TOOLCHAIN_PATH=... (command line or a CLion CMake profile) is not
# seen by the nested detection project, whose find_program() then runs with no
# hint and the toolchain appears "not found". Setting it here makes the -D path
# work without requiring a process/user environment variable.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES ARM_GNU_TOOLCHAIN_PATH)

set(_arm_toolchain_bin_hints "")
if(ARM_GNU_TOOLCHAIN_PATH)
  list(APPEND _arm_toolchain_bin_hints "${ARM_GNU_TOOLCHAIN_PATH}/bin")
endif()
if(DEFINED ENV{ARM_GNU_TOOLCHAIN_PATH})
  list(APPEND _arm_toolchain_bin_hints "$ENV{ARM_GNU_TOOLCHAIN_PATH}/bin")
endif()

find_program(CMAKE_C_COMPILER   NAMES arm-none-eabi-gcc     HINTS ${_arm_toolchain_bin_hints})
find_program(CMAKE_CXX_COMPILER NAMES arm-none-eabi-g++     HINTS ${_arm_toolchain_bin_hints})
find_program(CMAKE_ASM_COMPILER NAMES arm-none-eabi-gcc     HINTS ${_arm_toolchain_bin_hints})
find_program(CMAKE_AR           NAMES arm-none-eabi-ar      HINTS ${_arm_toolchain_bin_hints})
find_program(CMAKE_OBJCOPY      NAMES arm-none-eabi-objcopy HINTS ${_arm_toolchain_bin_hints})
find_program(CMAKE_OBJDUMP      NAMES arm-none-eabi-objdump HINTS ${_arm_toolchain_bin_hints})
find_program(CMAKE_SIZE         NAMES arm-none-eabi-size    HINTS ${_arm_toolchain_bin_hints})
find_program(CMAKE_GDB          NAMES arm-none-eabi-gdb     HINTS ${_arm_toolchain_bin_hints})

if(NOT CMAKE_C_COMPILER OR NOT CMAKE_CXX_COMPILER)
  message(FATAL_ERROR
    "arm-none-eabi-gcc/g++ were not found.\n"
    "Set ARM_GNU_TOOLCHAIN_PATH to the toolchain root directory "
    "(the one that contains bin/), or add its bin directory to PATH.")
endif()

set(_stm32_cpu_flags "-mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard")

set(CMAKE_C_FLAGS_INIT   "${_stm32_cpu_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_stm32_cpu_flags}")
set(CMAKE_ASM_FLAGS_INIT "${_stm32_cpu_flags}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "${_stm32_cpu_flags}")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE NEVER)
