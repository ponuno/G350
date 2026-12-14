#!/bin/sh
set -e
mkdir -p /home/vasya/hostdeps /home/vasya/hostdebs /home/vasya/tools
cd /home/vasya/hostdebs || exit 1
for p in libllvmspirvlib-20-dev libllvmspirvlib20.1 spirv-headers spirv-tools-dev spirv-tools-headers spirv-tools bison flex; do
  [ -f ${p}_*.deb ] || apt-get download $p >/dev/null 2>&1 || echo "download failed: $p"
done
ls *.deb | wc -l
for d in *.deb; do dpkg-deb -x "$d" /home/vasya/hostdeps; done
mkdir -p /home/vasya/tools/bison /home/vasya/tools/flex
dpkg-deb -x bison_*.deb /home/vasya/tools/bison 2>/dev/null || true
dpkg-deb -x flex_*.deb /home/vasya/tools/flex 2>/dev/null || true
echo ===PC
find /home/vasya/hostdeps -name '*.pc' | head
echo ===BISON
/home/vasya/tools/bison/usr/bin/bison --version 2>/dev/null | head -1
/home/vasya/tools/flex/usr/bin/flex --version 2>/dev/null
