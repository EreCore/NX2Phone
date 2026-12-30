# The simulator's compiler: static AArch64 programs that run under QEMU.
# Project maintainer: EreCore (Dean Schroeder)
if(NOT DEFINED NX2P_TOOLS)
  set(NX2P_TOOLS "${CMAKE_SOURCE_DIR}/external/toolchain/host/usr/bin")
endif()
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER "${NX2P_TOOLS}/aarch64-linux-gnu-gcc")
set(CMAKE_CXX_COMPILER "${NX2P_TOOLS}/aarch64-linux-gnu-g++")
set(CMAKE_ASM_COMPILER "${NX2P_TOOLS}/aarch64-linux-gnu-gcc")
set(CMAKE_AR "${NX2P_TOOLS}/aarch64-linux-gnu-ar")
set(CMAKE_RANLIB "${NX2P_TOOLS}/aarch64-linux-gnu-ranlib")
set(CMAKE_C_FLAGS_INIT "-march=armv8.2-a+crypto -mtune=cortex-a78")
# Closest QEMU model to the Switch 2's Cortex-A78C (QEMU has no A78C).
# The shared toolchain's QEMU wants its libcapstone from the folder beside it.
set(CMAKE_CROSSCOMPILING_EMULATOR
    "/usr/bin/env;LD_LIBRARY_PATH=${NX2P_TOOLS}/../lib;${NX2P_TOOLS}/qemu-aarch64;-cpu;cortex-a78ae")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
