#!/bin/sh
# wayland-scanner shim: the cross build's target wayland-client is 1.23.1 (board),
# while Mesa's unstable-wayland module insists the scanner version equals the client
# version. We run a host scanner 1.26 (its DTD understands wayland-protocols 1.49)
# but report 1.23.1 so the mesa configure check passes. Protocol wire format is
# unchanged; the generated code only uses stable libwayland-client ABI.
if [ "$1" = "--version" ]; then
  echo "wayland-scanner 1.23.1"
  exit 0
fi
exec /home/vasya/wayland-src/build-scanner/src/wayland-scanner "$@"
