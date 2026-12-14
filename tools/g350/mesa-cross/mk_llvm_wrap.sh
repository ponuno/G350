#!/bin/sh
set -e
mkdir -p /home/vasya/llvm-lib
ln -sf /usr/lib/llvm-20/lib/libclang-cpp.so.20.1 /home/vasya/llvm-lib/libclang-cpp.so
for f in /usr/lib/llvm-20/lib/libLLVM*.so*; do ln -sf "$f" /home/vasya/llvm-lib/; done
cat > /home/vasya/bin/llvm-config <<'EOF'
#!/bin/sh
if [ "$1" = "--libdir" ]; then
  echo /home/vasya/llvm-lib
  exit 0
fi
exec /usr/bin/llvm-config-20 "$@"
EOF
chmod +x /home/vasya/bin/llvm-config
ls -la /home/vasya/llvm-lib | head
