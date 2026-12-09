#!/bin/sh
# Baseline (small shared buffer) with more headroom for unswappable GPU allocations:
# lower free-memory reserves and a smaller glibc arena cap for the 80-thread process.
cd /storage/roms/ports/gtav-g350 || exit 1
pkill -9 gtav_fast 2>/dev/null
pkill -9 guestpager 2>/dev/null
for p in $(pgrep -f '/tmp/run_focus.sh'); do [ "$p" != "$$" ] && kill -9 "$p" 2>/dev/null; done
sleep 2
for c in /sys/devices/system/cpu/cpu*/cpufreq; do echo performance > "$c/scaling_governor" 2>/dev/null; done
echo mq-deadline > /sys/block/mmcblk1/queue/scheduler 2>/dev/null
echo 4096 > /sys/block/mmcblk1/queue/read_ahead_kb 2>/dev/null
sysctl -w vm.swappiness=200 >/dev/null 2>&1
sysctl -w vm.watermark_scale_factor=100 >/dev/null 2>&1
sysctl -w vm.min_free_kbytes=16384 >/dev/null 2>&1
sysctl -w vm.overcommit_memory=1 >/dev/null 2>&1
sysctl -w vm.extfrag_threshold=100 >/dev/null 2>&1
sysctl -w vm.compaction_proactiveness=50 >/dev/null 2>&1
sysctl -w vm.defrag_mode=1 >/dev/null 2>&1
sysctl -w vm.watermark_boost_factor=0 >/dev/null 2>&1
echo 3 > /proc/sys/vm/drop_caches 2>/dev/null
: > /tmp/focus_out.txt
: > /tmp/memlog.txt
rm -rf runtime/logs/guest_front
setsid nohup sh /tmp/run_focus.sh 600 \
  'GTAV_NO_SHADER_PRELOAD=1 GTAV_RING_SSBO=1 GTAV_GUEST_WRITEBACK_ALL=1 GTAV_GUEST_SHOT=100 MALLOC_ARENA_MAX=3 GTAV_LASTDRAWS=1' \
  '' > /tmp/focus_out.txt 2>&1 < /dev/null &

for i in $(seq 1 90); do
  P=$(pgrep -f gtav_fast | head -1)
  [ -n "$P" ] && break
  sleep 2
done
[ -n "$P" ] && setsid nohup /tmp/guestpager "$P" 5 > /tmp/pager.log 2>&1 < /dev/null &

t=0
while [ $t -lt 600 ]; do
  sleep 10
  t=$((t + 10))
  P2=$(pgrep -f gtav_fast | head -1)
  if [ -z "$P2" ]; then echo "+${t}s process gone" >> /tmp/memlog.txt; break; fi
  RB=$(awk '/read_bytes/{print $2}' /proc/$P2/io 2>/dev/null)
  RSS=$(awk '/VmRSS/{print $2}' /proc/$P2/status 2>/dev/null)
  SW=$(awk '/VmSwap/{print $2}' /proc/$P2/status 2>/dev/null)
  FR=$(grep -a -o 'replay frame [0-9]*' data/logs/gtav.log 2>/dev/null | tail -1 | awk '{print $3}')
  A=$(awk '/MemAvailable/{print $2}' /proc/meminfo)
  SF=$(awk '/SwapFree/{print $2}' /proc/meminfo)
  echo "+${t}s frame=${FR:-?} rb=${RB:-?} rss=${RSS:-?} sw=${SW:-?} avail=${A} sf=${SF}" >> /tmp/memlog.txt
done
pkill -9 guestpager 2>/dev/null
echo "=== final"
tail -8 /tmp/memlog.txt
grep -a 'Shared memory' data/logs/gtav.log | tail -3 | cut -c1-200
grep -a 'replay frame' data/logs/gtav.log | tail -2 | cut -c1-140
echo "=== lastdraws"
cat data/logs/lastdraws.txt 2>/dev/null | head -40
ls runtime/logs/guest_front 2>/dev/null | tail -3
dmesg | tail -4
