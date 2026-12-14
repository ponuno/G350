#!/bin/sh
set -e
ls /usr/lib/llvm-20/include/clang/Config/config.h 2>/dev/null && exit 0
mkdir -p /home/vasya/hostdebs
cd /home/vasya/hostdebs || exit 1
for p in libclang-common-20-dev libclang-20-dev; do
  [ -f ${p}_*.deb ] || apt-get download $p >/dev/null 2>&1 || echo "download failed: $p"
done
ls libclang*
for d in libclang*.deb; do dpkg-deb -x "$d" /home/vasya/hostdeps; done
find /home/vasya/hostdeps -path '*clang/Config/config.h' | head -2
