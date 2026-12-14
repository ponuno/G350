#!/bin/sh
set -e
cd /home/vasya/mesa/mesa-26.3.2/build-panvk/src/panfrost/vulkan || exit 1
llvm-strip-20 --strip-debug -o /tmp/libvulkan_panfrost_2632_stripped.so libvulkan_panfrost.so
ls -la libvulkan_panfrost.so /tmp/libvulkan_panfrost_2632_stripped.so
cp /tmp/libvulkan_panfrost_2632_stripped.so /mnt/c/Users/vasya/AppData/Local/Temp/opencode/libvulkan_panfrost_2632.so
md5sum /tmp/libvulkan_panfrost_2632_stripped.so
