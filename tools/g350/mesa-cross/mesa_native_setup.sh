#!/bin/sh
set -e
export PATH=/home/vasya/bin:$HOME/.local/bin:/home/vasya/tools/bison/usr/bin:/home/vasya/tools/flex/usr/bin:$PATH
export PKG_CONFIG_PATH=/home/vasya/hostdeps/usr/lib/x86_64-linux-gnu/pkgconfig:/home/vasya/hostdeps/usr/share/pkgconfig
export LLVM_CONFIG=/home/vasya/bin/llvm-config
cd /home/vasya/mesa/mesa-26.3.2 || exit 1
rm -rf build-native
meson setup build-native \
  -Dmesa-clc=enabled -Dgallium-drivers= -Dvulkan-drivers= -Dllvm=enabled \
  -Dbuild-tests=false -Dtools= -Dglx=disabled -Degl=disabled -Dplatforms= -Dgbm=disabled \
  -Dwerror=false -Dbuildtype=release 2>&1 | tail -10
