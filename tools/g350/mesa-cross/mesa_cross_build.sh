#!/bin/sh
set -e
cd /home/vasya/mesa/mesa-26.3.2 || exit 1
export PATH=/home/vasya/mesa/mesa-26.3.2/build-native/src/compiler/clc:/home/vasya/mesa/mesa-26.3.2/build-native/src/compiler/spirv:/home/vasya/.local/bin:/home/vasya/bin:/home/vasya/tools/bison/usr/bin:/home/vasya/tools/flex/usr/bin:$PATH
unset PKG_CONFIG_PATH PKG_CONFIG_LIBDIR PKG_CONFIG_SYSROOT_DIR
time ninja -C build-panvk 2>&1 | tail -25
echo ===LIB
find build-panvk -name 'libvulkan_panfrost.so*' -o -name 'panfrost_icd*' | head
