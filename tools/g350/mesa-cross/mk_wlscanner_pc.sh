#!/bin/sh
set -e
mkdir -p /home/vasya/pc
cat > /home/vasya/pc/wayland-scanner.pc <<'EOF'
prefix=/home/vasya
includedir=${prefix}/hostdeps/usr/include

datarootdir=/usr/share
pkgdatadir=${datarootdir}/wayland
bindir=${prefix}/bin
wayland_scanner=${bindir}/wayland-scanner

Name: Wayland Scanner
Description: Wayland scanner
Version: 1.23.1
Cflags: -I${includedir}
EOF
pkg-config --variable=wayland_scanner wayland-scanner --define-variable= 2>/dev/null || true
PKG_CONFIG_PATH=/home/vasya/pc pkg-config --modversion wayland-scanner
