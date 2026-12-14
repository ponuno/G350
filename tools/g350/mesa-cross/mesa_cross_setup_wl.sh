#!/bin/sh
cd /home/vasya/mesa/mesa-26.3.2 || exit 1
export PATH=/home/vasya/mesa/mesa-26.3.2/build-native/src/compiler/clc:/home/vasya/mesa/mesa-26.3.2/build-native/src/compiler/spirv:/home/vasya/.local/bin:/home/vasya/bin:/home/vasya/tools/bison/usr/bin:/home/vasya/tools/flex/usr/bin:$PATH
unset PKG_CONFIG_LIBDIR PKG_CONFIG_SYSROOT_DIR
export PKG_CONFIG_PATH=/home/vasya/pc
export PKG_CONFIG_PATH_FOR_BUILD=/home/vasya/pc
rm -rf build-panvk
meson setup build-panvk --cross-file ../cross-aarch64-3.txt \
  -Dvulkan-drivers=panfrost -Dgallium-drivers= -Dglx=disabled -Degl=disabled -Dgbm=disabled \
  -Dplatforms=wayland -Dbuild-tests=false -Dtools= -Dllvm=disabled -Dmesa-clc=system -Dwerror=false \
  -Dbuildtype=debugoptimized -Db_ndebug=false 2>&1 | tail -14
