#!/bin/sh
cd /proc/device-tree || exit 1
ls | grep -i -E 'gpu|mali'
for f in gpu* mali*; do
  [ -d "$f" ] || continue
  echo "== $f"
  ls "$f"
  for p in "$f/compatible" "$f/status" "$f/dma-coherent"; do
    [ -e "$p" ] && { printf '%s: ' "$p"; tr -d '\0' < "$p"; echo; }
  done
done
echo "== coherent props"
find /proc/device-tree -maxdepth 2 -name '*coherent*' 2>/dev/null | head
