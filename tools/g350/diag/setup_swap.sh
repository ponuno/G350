#!/bin/sh
# Re-create the swap the port needs on the 1 GB board (zram 1 GB + 768 MB file). A power cycle
# loses both, and without them the game stalls allocating the 512 MB shared-memory buffer.
set -u
echo "=== before"
free -m | sed -n '1,3p'

if ! grep -q zram0 /proc/swaps 2>/dev/null; then
  if [ ! -e /dev/zram0 ]; then
    modprobe zram num_devices=1 || modprobe zram || true
  fi
  if [ -e /dev/zram0 ]; then
    if command -v zramctl >/dev/null 2>&1; then
      zramctl --reset /dev/zram0 2>/dev/null || true
      zramctl --find --size 1024M --algorithm lz4 2>/dev/null || zramctl --find --size 1024M 2>/dev/null || true
    fi
    echo 1073741824 > /sys/block/zram0/disksize 2>/dev/null || true
    mkswap /dev/zram0 >/dev/null 2>&1 || true
    swapon /dev/zram0 2>/dev/null || true
  fi
fi

if ! grep -q gtav_swapfile /proc/swaps 2>/dev/null; then
  if [ ! -f /storage/gtav_swapfile ]; then
    dd if=/dev/zero of=/storage/gtav_swapfile bs=1M count=768 status=none
    chmod 600 /storage/gtav_swapfile
    mkswap /storage/gtav_swapfile >/dev/null
  fi
  swapon /storage/gtav_swapfile 2>/dev/null || true
fi

echo "=== after"
free -m | sed -n '1,3p'
cat /proc/swaps
