#!/bin/sh
set -e
export PATH=/home/vasya/.local/bin:/home/vasya/bin:$PATH
export PKG_CONFIG_PATH=/home/vasya/hostdeps/usr/lib/x86_64-linux-gnu/pkgconfig
cd /home/vasya/wayland-src || exit 1
meson configure build-scanner \
  -Dc_args=-I/home/vasya/hostdeps/usr/include \
  -Dc_link_args=-L/home/vasya/hostdeps/usr/lib/x86_64-linux-gnu >/dev/null
ninja -C build-scanner src/wayland-scanner 2>&1 | tail -3
build-scanner/src/wayland-scanner --version 2>&1 | head -2
