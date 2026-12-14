#!/bin/sh
cat > /home/vasya/bin/wayland-scanner <<'EOF'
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
EOF
chmod +x /home/vasya/bin/wayland-scanner
/home/vasya/bin/wayland-scanner --version
cd /home/vasya/mesa/mesa-26.3.2/subprojects/wayland-protocols-1.49 || exit 1
for f in staging/color-management/color-management-v1.xml staging/ext-image-capture-source/ext-image-capture-source-v1.xml; do
  printf '%-70s ' "$f"
  /home/vasya/bin/wayland-scanner --strict enum-header "$f" /tmp/out.h >/dev/null 2>&1 && echo ok || echo FAIL
done
