#!/bin/sh
BASE=/storage/roms/gtav
CAND=$BASE/runtime_candidate27
SPIRV=$BASE/spirv_bda
USER=$BASE/data/user
export XDG_RUNTIME_DIR=/var/run/0-runtime-dir WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland

for p in $(pgrep -f gtav_fast_candidate); do kill -9 $p 2>/dev/null; done
sleep 2

mkdir -p "$USER/B13EBABEBABEBABE" "$BASE/logs"
mountpoint -q "$USER/B13EBABEBABEBABE" 2>/dev/null || mount --bind "$USER/0000000000000000" "$USER/B13EBABEBABEBABE" 2>/dev/null

export MALI_WAYLAND_AFBC=0 LD_LIBRARY_PATH=$CAND MALLOC_ARENA_MAX=1
export GTAV_NATIVE_OFFSCREEN_CAPTURE=1
export GTAV_NATIVE_NO_MSAA=1 GTAV_NO_SHADER_PRELOAD=1
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/mali.json
export PLUME_NO_PIPELINE_CACHE=1 PLUME_NO_PIPELINE_CACHE_SEED=1
unset GTAV_NATIVE_NO_EVICT
export GTAV_GR52_RESERVE_TARGETS=1
export GTAV_SHADER_TRACE=1
export GTAV_NATIVE_SKIP_DEPTH_RESOLVES=1
cd "$CAND" || exit 1
F=$BASE/logs/gr52_bda_nodepth.log
: > $F; : > /tmp/run_trim.out
setsid ./gtav_fast_candidate --game_data_root=$BASE/data/game --update_data_root=$BASE/data/update \
  --user_data_root=$USER --gpu_plugin=xenos --headless=true --gtav_native=on \
  --gpu_skip_rendering=true --vulkan_skip_rendering_small_shared_memory=true \
  --vulkan_require_fill_mode_non_solid=false --vulkan_require_geometry_shader=false --gpu_skip_rendering_lag_ms=0 --vulkan_device=0 \
  --vsync=false --gtav_native_vsync=true --vulkan_empty_paint=true \
  --window_width=1280 --window_height=720 --gtav_native_async_pipelines=true \
  --gtav_native_render_scale=0.5 --gtav_native_texture_budget_mb=16 --gtav_native_texture_max_dim=32 \
  --gtav_native_buffer_budget_mb=4 --gtav_native_target_budget_mb=768 --gtav_native_target_idle_frames=300 --gtav_native_target_pool_mb=0 --gtav_native_spirv_dir=$SPIRV \
  --gtav_native_compile=false --gtav_native_save_missing_shaders=true --gtav_native_stats=true \
  --gtav_native_draw_clears=false --occlusion_query_enable=false --gtav_fps_limit=30 \
  --input_script=$BASE/input_hold.txt \
  --log_level=info --log_file=$F > /tmp/run_trim.out 2>&1 &
P=$!
echo "pid=$P"
i=0
while [ $i -lt 1800 ]; do
  sleep 20; i=$((i+20))
  kill -0 $P 2>/dev/null || { echo "DIED t=$i"; break; }
  FR=$(grep -a 'replay frame' $F | tail -1 | sed -n 's/.*replay frame \([0-9]*\).*/\1/p')
  AV=$(grep MemAvailable /proc/meminfo | awk '{print $2}')
  echo "t=$i frame=$FR avail=${AV}kB" >> $BASE/logs/gr52_bda_trim.log
done
echo TRIM_DONE
