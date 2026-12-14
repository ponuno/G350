#!/bin/sh
set -e
mkdir -p /home/vasya/llvm-lib/clang
ln -sfn /usr/lib/llvm-20/lib/clang/20 /home/vasya/llvm-lib/clang/20
ls -la /home/vasya/llvm-lib/clang/
cd /home/vasya/mesa/mesa-26.3.2 || exit 1
rm -f /tmp/t.spv
build-native/src/compiler/clc/mesa_clc -o /tmp/t.spv /tmp/t.cl 2>&1 | head -4
ls -la /tmp/t.spv
