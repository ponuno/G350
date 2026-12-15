#!/bin/sh
# GR52 MINI (RK3562 / Mali-G52, vendor blob g29p1-12eac0) test run.
# Trace resolves with eviction enabled and 32 slots reserved for render surfaces.
# Choose one experiment per process. Presence flags must be unset, even "0" enables them.
mode=${1:-control}
unset GTAV_GR52_LOCAL_TEXTURES GTAV_GR52_STRIP_SHOT_DIR PLUME_GR52_ONE_VIEWPORT GTAV_GR52_STRIP GTAV_GR52_SCENE_CACHE GTAV_GR52_BATCH_RESOLVES
unset GTAV_GR52_SERIAL_DRAW GTAV_GR52_SNAPSHOT_SETS GTAV_GR52_SPLIT_PITCH GTAV_GR52_TRANSFER GTAV_GR52_SINGLE_RESOLVE
unset GTAV_GR52_GUEST64 GTAV_GR52_RESOLVE_BOUNDARY GTAV_FLUSH_NEW_FB GTAV_FLUSH_EVERY_DRAW GTAV_FLUSH_EVERY_RESOLVE
case "$mode" in
  control) ;;
  guest64) export GTAV_GR52_GUEST64=1 ;;
  boundary|boundary-depth) export GTAV_GR52_RESOLVE_BOUNDARY=1 ;;
  # Set both flags explicitly so the existing PR 9 binary can run this probe too.
  boundary-mrt|boundary-mrt-depth|boundary-local|boundary-local-depth)
    export GTAV_GR52_RESOLVE_BOUNDARY=1 GTAV_GR52_STRIP=1 GTAV_GR52_GUEST64=1 PLUME_GR52_ONE_VIEWPORT=1
    case "$mode" in boundary-local*) export GTAV_GR52_LOCAL_TEXTURES=1 ;; esac
    ;;
  boundary-strip64) export GTAV_GR52_RESOLVE_BOUNDARY=1 GTAV_GR52_STRIP=1 GTAV_GR52_GUEST64=1 ;;
  boundary-strip-vp) export GTAV_GR52_RESOLVE_BOUNDARY=1 GTAV_GR52_STRIP=1 PLUME_GR52_ONE_VIEWPORT=1 ;;
  boundary-strip) export GTAV_GR52_RESOLVE_BOUNDARY=1 GTAV_GR52_STRIP=1 ;;
  boundary-cache) export GTAV_GR52_RESOLVE_BOUNDARY=1 GTAV_GR52_SCENE_CACHE=1 ;;
  boundary-batch) export GTAV_GR52_RESOLVE_BOUNDARY=1 GTAV_GR52_BATCH_RESOLVES=1 ;;
  guest64-boundary) export GTAV_GR52_GUEST64=1 GTAV_GR52_RESOLVE_BOUNDARY=1 ;;
  single) export GTAV_GR52_SINGLE_RESOLVE=1 ;;
  single-transfer) export GTAV_GR52_SINGLE_RESOLVE=1 GTAV_GR52_TRANSFER=1 ;;
  pitch) export GTAV_GR52_SPLIT_PITCH=1 ;;
  transfer) export GTAV_GR52_TRANSFER=1 ;;
  serial) export GTAV_GR52_SERIAL_DRAW=1 ;;
  snapshot) export GTAV_GR52_SNAPSHOT_SETS=1 ;;
  both) export GTAV_GR52_SERIAL_DRAW=1 GTAV_GR52_SNAPSHOT_SETS=1 ;;
  *) echo "Usage: $0 [control|guest64|boundary|boundary-mrt|boundary-mrt-depth|boundary-local|boundary-local-depth|boundary-strip|boundary-strip64|boundary-strip-vp|boundary-cache|boundary-depth|boundary-batch|guest64-boundary|single|single-transfer|pitch|transfer|snapshot|serial|both]" >&2; exit 2 ;;
esac
BASE=/storage/roms/gtav
CAND=$BASE/runtime_candidate27
SPIRV=${GTAV_GR52_SPIRV_DIR:-$BASE/spirv_bda}
case "$mode" in
  guest64|boundary|boundary-*|guest64-boundary) SPIRV=$BASE/spirv_bda ;;
esac
if [ ! -d "$SPIRV" ]; then
  echo "Missing shader directory: $SPIRV" >&2
  exit 1
fi
USER=$BASE/data/user
export XDG_RUNTIME_DIR=/var/run/0-runtime-dir WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland

if pgrep -f '(^|/)gtav_fast_candidate( |$)' >/dev/null; then
  echo "gtav_fast_candidate already running" >&2
  exit 1
fi

mkdir -p "$USER/B13EBABEBABEBABE" "$BASE/logs"
mountpoint -q "$USER/B13EBABEBABEBABE" 2>/dev/null || mount --bind "$USER/0000000000000000" "$USER/B13EBABEBABEBABE" 2>/dev/null

export MALI_WAYLAND_AFBC=0 LD_LIBRARY_PATH=$CAND MALLOC_ARENA_MAX=1
export GTAV_NATIVE_OFFSCREEN_CAPTURE=1
case "$mode" in
  boundary-local-depth) export GTAV_GR52_STRIP_SHOT_DIR="$CAND/logs/gr52_local_depth/shots" ;;
  boundary-mrt-depth) export GTAV_GR52_STRIP_SHOT_DIR="$CAND/logs/gr52_mrt_depth/shots" ;;
  boundary-local) export GTAV_GR52_STRIP_SHOT_DIR="$CAND/logs/gr52_local/shots" ;;
  boundary-mrt|boundary-strip64) export GTAV_GR52_STRIP_SHOT_DIR="$CAND/logs/gr52_strip64/shots" ;;
  boundary-strip-vp) export GTAV_GR52_STRIP_SHOT_DIR="$CAND/logs/gr52_strip_vp/shots" ;;
esac
export GTAV_NATIVE_NO_MSAA=1 GTAV_NO_SHADER_PRELOAD=1
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/mali.json
export PLUME_NO_PIPELINE_CACHE=1 PLUME_NO_PIPELINE_CACHE_SEED=1
case "$mode" in
  boundary-depth|boundary-mrt-depth|boundary-local-depth) unset GTAV_NATIVE_SKIP_DEPTH_RESOLVES ;;
  *) export GTAV_NATIVE_SKIP_DEPTH_RESOLVES=1 ;;
esac
export GTAV_RESOLVE_TRACE=1
unset GTAV_NATIVE_NO_EVICT
export GTAV_GR52_RESERVE_TARGETS=1
cd "$CAND" || exit 1
RUN=$BASE/logs/gr52_guard_${mode}_$(date +%Y%m%d_%H%M%S)_$$
F=$RUN.log
E=$RUN.err
echo "mode=$mode spirv=$SPIRV log=$F stderr=$E"
mkdir -p "$CAND/logs" || exit 1
shot=0
if [ -n "${GTAV_GR52_STRIP:-}" ]; then shot=1; fi  # backend captures the matching frame
setsid ./gtav_fast_candidate --game_data_root=$BASE/data/game --update_data_root=$BASE/data/update \
  --user_data_root=$USER --gpu_plugin=xenos --headless=true --gtav_native=on \
  --gpu_skip_rendering=true --vulkan_skip_rendering_small_shared_memory=true \
  --vulkan_require_fill_mode_non_solid=false --vulkan_require_geometry_shader=false --gpu_skip_rendering_lag_ms=0 --vulkan_device=0 \
  --vsync=false --gtav_native_vsync=true --vulkan_empty_paint=true \
  --window_width=1280 --window_height=720 --gtav_native_async_pipelines=true --gtav_native_record_thread=false \
  --gtav_native_render_scale=0.5 --gtav_native_texture_budget_mb=16 --gtav_native_texture_max_dim=32 \
  --gtav_native_buffer_budget_mb=4 --gtav_native_target_budget_mb=768 --gtav_native_target_idle_frames=300 --gtav_native_target_pool_mb=0 --gtav_native_spirv_dir="$SPIRV" \
  --gtav_native_compile=false --gtav_native_save_missing_shaders=true --gtav_native_stats=true \
  --gtav_native_draw_clears=false --occlusion_query_enable=false --gtav_fps_limit=30 \
  --input_script=$BASE/input_hold.txt \
  --log_level=info --log_file=$F > $E 2>&1 &
P=$!
echo "pid=$P"
i=0
while [ $i -lt 1800 ]; do
  sleep 20; i=$((i+20))
  kill -0 $P 2>/dev/null || { echo "DIED t=$i"; break; }
  FR=$(grep -a 'replay frame' $F | tail -1 | sed -n 's/.*replay frame \([0-9]*\).*/\1/p')
  if [ "$shot" = 0 ] && [ "${FR:-0}" -ge 1800 ]; then
    touch "$CAND/logs/shot_request" && shot=1
  fi
  AV=$(grep MemAvailable /proc/meminfo | awk '{print $2}')
  echo "t=$i frame=$FR avail=${AV}kB" >> "$RUN.trim"
done
echo TRIM_DONE
