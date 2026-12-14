#!/bin/sh
set -e
cd /home/vasya/mesa/mesa-26.3.2 || exit 1
export PATH=/home/vasya/bin:$HOME/.local/bin:/home/vasya/tools/bison/usr/bin:/home/vasya/tools/flex/usr/bin:$PATH
export PKG_CONFIG_PATH=/home/vasya/pc:/home/vasya/spv-tools-out/lib/pkgconfig:/home/vasya/hostdeps/usr/lib/x86_64-linux-gnu/pkgconfig:/home/vasya/hostdeps/usr/share/pkgconfig
export LLVM_CONFIG=/home/vasya/bin/llvm-config
rm -rf build-native
meson setup build-native \
  -Dmesa-clc=enabled -Dinstall-mesa-clc=true \
  -Dgallium-drivers= -Dvulkan-drivers= -Dllvm=enabled \
  -Dbuild-tests=false -Dtools= -Dglx=disabled -Degl=disabled -Dplatforms= -Dgbm=disabled \
  -Dwerror=false -Dbuildtype=release 2>&1 | tail -6
echo ===TARGETS
ninja -C build-native -t targets all 2>/dev/null | grep -E 'mesa_clc|vtn_bindgen2' | head -6
