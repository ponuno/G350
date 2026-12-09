#!/bin/sh
# usage: run_focus.sh SECONDS "ENV=1 ..." "extra flags"
# Launches the port and keeps its window focused+fullscreen (a window hidden behind fullscreen
# EmulationStation gets frame callbacks at ~1 Hz, capping the port at one frame per second).
DUR=${1:-180}
ENVS=$2
FLAGS=$3
cd /storage/roms/ports/gtav-g350 || exit 1
export XDG_RUNTIME_DIR=/run/0-runtime-dir WAYLAND_DISPLAY=wayland-1 SWAYSOCK=/run/0-runtime-dir/sway-ipc.0.sock
export SDL_VIDEO_DRIVER=wayland

pkill -9 gtav_fast 2>/dev/null
pkill -9 -f run_measured.sh 2>/dev/null
pkill -9 -f '/tmp/gta_run.sh' 2>/dev/null
sleep 2
swaymsg 'output * dpms on' >/dev/null 2>&1
swaymsg workspace 2 >/dev/null 2>&1
: > data/logs/gtav.log
: > /tmp/run.out
rm -f runtime/shader_cache/pipelines.bin
if [ -n "$ENVS" ]; then export $ENVS; fi

UPT=$(cut -d' ' -f1 /proc/uptime)
setsid sh run_measured.sh runtime data \
  --vulkan_no_paint=true --window_width=640 --window_height=480 \
  --input_script=/storage/roms/ports/gtav-g350/input.txt \
  --gtav_native_async_pipelines=false $FLAGS \
  > /tmp/run.out 2>&1 < /dev/null &
MPID=$!

raise() {
  swaymsg '[title="GTA V"] focus' >/dev/null 2>&1
  swaymsg '[title="GTA V"] fullscreen enable' >/dev/null 2>&1
  swaymsg '[title="GTA V"] border none' >/dev/null 2>&1
}

t=0
first_frame_at=0
while [ "$t" -lt "$DUR" ]; do
  raise
  if [ "$first_frame_at" = 0 ] && grep -aq 'replay frame' data/logs/gtav.log 2>/dev/null; then
    first_frame_at=$t
    echo "first replay line at +${t}s" >> /tmp/run.out
  fi
  sleep 2
  t=$((t + 2))
done

echo "=== done at +${t}s"
echo "--- window"; swaymsg -t get_tree 2>/dev/null | tr '{' '\n' | grep '"focused": true' | head -2
L=$(ls -t data/logs/run-*.log | head -1)
echo "RUNLOG=$L presents=$(grep -a -c 'present_image enter' $L)"
echo "--- frames"; grep -a -o 'replay frame [0-9]*' data/logs/gtav.log | tail -3
grep -a 'replay frame' data/logs/gtav.log | tail -2
echo "--- trace tail"; grep -a 'trace frame' data/logs/gtav.log | tail -3
echo "--- dump"; ls -l data/logs/native_dump/frame_1 2>/dev/null
echo "--- dumps"; ls -l runtime/logs/guest_front 2>/dev/null | tail -4
echo "--- faults"
dmesg | awk -v t="$UPT" '{ s=$1; gsub(/[^0-9.]/,"",s); if (s+0>t+0) print }' > /tmp/thisrun.dmesg
wc -l < /tmp/thisrun.dmesg
grep -a -c 'Page fault' /tmp/thisrun.dmesg
grep -a -c 'DATA_INVALID_FAULT' /tmp/thisrun.dmesg
pkill -9 gtav_fast 2>/dev/null
