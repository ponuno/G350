#!/bin/sh
# Skip the first scene's composite pixel shader and trace every draw that is entered, to see which
# draw hangs the GPU after the intro.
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
rm -rf runtime/logs/guest_front
setsid nohup sh /tmp/run_focus.sh 420 \
  'GTAV_NO_SHADER_PRELOAD=1 GTAV_RING_SSBO=1 GTAV_GUEST_WRITEBACK_ALL=1 GTAV_GUEST_SHOT=100 MALLOC_ARENA_MAX=3 GTAV_TRACE_ENTRY=1 GTAV_NATIVE_SKIP_PS=43AF6859173C0770' \
  '--log_flush_interval=1' > /tmp/focus_out.txt 2>&1 < /dev/null &

t=0
while [ $t -lt 420 ]; do
  sleep 15
  t=$((t + 15))
  P2=$(pgrep -f gtav_fast | head -1)
  if [ -z "$P2" ]; then echo "+${t}s process gone" >> /tmp/memlog.txt; break; fi
done
echo "=== final"
tail -4 /tmp/memlog.txt
grep -a 'replay frame' data/logs/gtav.log | tail -3 | cut -c1-160
echo "=== last enter lines"
grep -a 'enter frame' data/logs/gtav.log | tail -25 | cut -c1-190
echo "=== tail"
tail -6 data/logs/gtav.log | cut -c1-190
dmesg | tail -4
