#!/bin/sh
set -e
cd /home/vasya/mesa/mesa-26.3.2 || exit 1
export PATH=/home/vasya/bin:$HOME/.local/bin:/home/vasya/tools/bison/usr/bin:/home/vasya/tools/flex/usr/bin:$PATH
export PKG_CONFIG_PATH=/home/vasya/pc:/home/vasya/spv-tools-out/lib/pkgconfig:/home/vasya/hostdeps/usr/lib/x86_64-linux-gnu/pkgconfig:/home/vasya/hostdeps/usr/share/pkgconfig
export LLVM_CONFIG=/home/vasya/bin/llvm-config
time ninja -C build-native src/compiler/clc/mesa_clc src/compiler/spirv/vtn_bindgen2 2>&1 | tail -12
ls -la build-native/src/compiler/clc/mesa_clc build-native/src/compiler/spirv/vtn_bindgen2
build-native/src/compiler/clc/mesa_clc --help 2>&1 | head -4
