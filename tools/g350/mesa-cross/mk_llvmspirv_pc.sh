#!/bin/sh
set -e
mkdir -p /home/vasya/pc
cat > /home/vasya/pc/LLVMSPIRVLib.pc <<'EOF'
prefix=/home/vasya/hostdeps/usr
exec_prefix=${prefix}
libdir=${prefix}/lib/x86_64-linux-gnu
includedir=${prefix}/include

Name: LLVMSPIRVLib
Description: LLVM/SPIR-V bi-directional translator
Version: 20.1.0.0
URL: https://github.com/KhronosGroup/SPIRV-LLVM-Translator

Libs: -L${libdir} -lLLVMSPIRVLib
Cflags: -I${includedir}
EOF
export PKG_CONFIG_PATH=/home/vasya/pc
pkg-config --cflags --libs LLVMSPIRVLib
