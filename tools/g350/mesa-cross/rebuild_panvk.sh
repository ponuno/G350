#!/bin/sh
set -e
export PATH=/home/vasya/mesa/mesa-26.3.2/build-native/src/compiler/clc:/home/vasya/mesa/mesa-26.3.2/build-native/src/compiler/spirv:/home/vasya/.local/bin:/home/vasya/bin:/home/vasya/tools/bison/usr/bin:/home/vasya/tools/flex/usr/bin:$PATH
unset PKG_CONFIG_PATH PG_CONFIG_PATH
cd /home/vasya/mesa/mesa-26.3.2 || exit 1
time ninja -C build-panvk src/panfrost/vulkan/libvulkan_panfrost.so 2>&1 | tail -4
cp build-panvk/src/panfrost/vulkan/libvulkan_panfrost.so /mnt/c/Users/vasya/AppData/Local/Temp/opencode/libvulkan_panfrost_2632.so
md5sum build-panvk/src/panfrost/vulkan/libvulkan_panfrost.so
