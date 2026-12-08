set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER clang-20)
set(CMAKE_CXX_COMPILER clang++-20)
set(CMAKE_C_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_ASM_COMPILER clang-20)
set(CMAKE_ASM_COMPILER_TARGET aarch64-linux-gnu)

set(CMAKE_SYSROOT /opt/gtav-sysroot)
# ReXGlue SDK the game links against. v0.6.0 needs SDK v0.10.0 + rexglue-sdk-gtav-linux.patch from
# this tree (mnk context API, pad_remap); override with -DGTAV_SDK_PREFIX=...
set(GTAV_SDK_PREFIX "/home/vasya/rexglue-v060/out/install/linux-arm64" CACHE PATH "ReXGlue SDK install prefix")
set(CMAKE_FIND_ROOT_PATH /opt/gtav-sysroot ${GTAV_SDK_PREFIX})

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(CMAKE_C_FLAGS_INIT "-march=armv8-a -mtune=cortex-a35 -mno-outline-atomics -fuse-ld=lld")
set(CMAKE_CXX_FLAGS_INIT "-march=armv8-a -mtune=cortex-a35 -mno-outline-atomics -fuse-ld=lld")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "-fuse-ld=lld")

set(PKG_CONFIG_EXECUTABLE /usr/bin/pkg-config)
set(ENV{PKG_CONFIG_SYSROOT_DIR} /opt/gtav-sysroot)
set(ENV{PKG_CONFIG_LIBDIR} "/opt/gtav-sysroot/usr/lib/aarch64-linux-gnu/pkgconfig:/opt/gtav-sysroot/usr/share/pkgconfig")
