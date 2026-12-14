#!/bin/sh
# Same as run_panvk_keystroke.sh, but with the locally built Mesa 26.3.2 panvk
# (ICD /storage/panvk/panfrost263.json) instead of the packaged 26.2.7 driver.
BASE=/storage/roms/ports/gtav-g350
CAND=$BASE/runtime_candidate27
SPIRV=$BASE/spirv_ssbo_full
USER=$BASE/data/user
export XDG_RUNTIME_DIR=/var/run/0-runtime-dir WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland SWAYSOCK=/var/run/0-runtime-dir/sway-ipc.0.sock

for p in $(pgrep -f gtav_fast_candidate); do kill -9 $p 2>/dev/null; done
for p in $(pgrep -f run_mem.sh); do kill -9 $p 2>/dev/null; done
sleep 2

pkill -x archr-launcher 2>/dev/null
systemctl stop bluetooth 2>/dev/null
systemctl stop systemd-timesyncd 2>/dev/null
pkill -x wireplumber 2>/dev/null
pkill -x pipewire 2>/dev/null
pkill -x pipewire-pulse 2>/dev/null
sync
echo 3 > /proc/sys/vm/drop_caches
echo 16384 > /proc/sys/vm/min_free_kbytes
echo 100 > /proc/sys/vm/watermark_scale_factor
echo 200 > /proc/sys/vm/swappiness
if [ -e /sys/block/zram0/comp_algorithm ]; then
  swapoff /dev/zram0 2>/dev/null
  echo zstd > /sys/block/zram0/comp_algorithm 2>/dev/null
  swapon /dev/zram0 2>/dev/null
fi
echo 200 > /proc/sys/vm/vfs_cache_pressure
[ -w /sys/kernel/mm/lru_gen/min_ttl_ms ] && echo 1000 > /sys/kernel/mm/lru_gen/min_ttl_ms
echo "=== after trims"
free -m | head -2

mkdir -p "$USER/B13EBABEBABEBABE"
mountpoint -q "$USER/B13EBABEBABEBABE" 2>/dev/null || mount --bind "$USER/0000000000000000" "$USER/B13EBABEBABEBABE"

export MALI_WAYLAND_AFBC=0 LD_LIBRARY_PATH=$CAND MALLOC_ARENA_MAX=1
export GTAV_RING_SSBO=1 GTAV_NATIVE_OFFSCREEN_CAPTURE=1
export GTAV_NATIVE_NO_MSAA=1
export GTAV_NO_SHADER_PRELOAD=1
export VK_ICD_FILENAMES=/storage/panvk/panfrost263.json
export PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1
export PLUME_NO_FEATURE_CHAIN=1
export PLUME_MIN_DEVICE_FEATURES=1
export PLUME_NO_PIPELINE_CACHE_SEED=1
export PLUME_NO_PIPELINE_CACHE=1
export GTAV_PIPEDBG=1
export GTAV_NATIVE_NO_EVICT=1
export GTAV_KMSG_FAULT_WATCH=1
# panvk 26.3 advertises 1.3 for v7, but the emulator needs every core-1.3 entry
# point (dynamic rendering, maintenance4) and panvk v7 does not provide them.
# MESA_VK_VERSION_OVERRIDE keeps the driver at the 1.0 surface the renderer uses.
export MESA_VK_VERSION_OVERRIDE=1.0
cd "$CAND" || exit 1
F=/storage/logs/run_panvk_2632.log
: > $F; : > /tmp/run_trim.out
setsid ./gtav_fast_candidate --game_data_root=$BASE/data/game --update_data_root=$BASE/data/update \
  --user_data_root=$USER --gpu_plugin=xenos --headless=true --gtav_native=on \
  --gpu_skip_rendering=true --vulkan_skip_rendering_small_shared_memory=true \
  --vulkan_require_fill_mode_non_solid=false --vulkan_require_geometry_shader=false --gpu_skip_rendering_lag_ms=0 --vulkan_device=0 \
  --vsync=false --gtav_native_vsync=true --vulkan_empty_paint=true \
  --window_width=640 --window_height=480 --gtav_native_async_pipelines=true \
  --gtav_native_render_scale=0.25 --gtav_native_texture_budget_mb=4 --gtav_native_texture_max_dim=8 \
  --gtav_native_buffer_budget_mb=1 --gtav_native_target_budget_mb=512 --gtav_native_target_idle_frames=300 --gtav_native_target_pool_mb=0 --gtav_native_spirv_dir=$SPIRV \
  --gtav_native_compile=false --gtav_native_save_missing_shaders=true --gtav_native_stats=true \
  --gtav_native_draw_clears=false --occlusion_query_enable=false --gtav_fps_limit=30 \
  --input_script=$BASE/input4.txt \
  --log_level=info --log_file=$F > /tmp/run_trim.out 2>&1 &
P=$!
echo "pid=$P"
i=0
while [ $i -lt 900 ]; do
  sleep 20; i=$((i+20))
  kill -0 $P 2>/dev/null || { echo "DIED t=$i"; break; }
  FR=$(grep -a 'replay frame' $F | tail -1 | sed -n 's/.*replay frame \([0-9]*\).*/\1/p')
  AV=$(grep MemAvailable /proc/meminfo | awk '{print $2}')
  echo "t=$i frame=$FR avail=${AV}kB" >> /storage/logs/trimrun2632.log
done
echo TRIM_DONE
