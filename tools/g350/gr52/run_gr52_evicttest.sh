#!/bin/sh
# GR52 MINI (RK3562 / Mali-G52, vendor blob g29p1-12eac0) test run.
# Trace resolves with eviction enabled and 32 slots reserved for render surfaces.
# Choose one experiment per process. Presence flags must be unset, even "0" enables them.
mode=${1:-control}
direct=
unset GTAV_GR52_SERIES GTAV_GR52_BULK_SETS GTAV_GR52_CHAIN GTAV_GR52_POOL_SETS
case "$mode" in
  direct|direct-fast|direct-bulk|direct-chain|direct-pool|direct-series) direct=$mode; mode=boundary-hdr-detail ;;
esac
unset GTAV_GR52_LOCAL_TEXTURES GTAV_GR52_STRIP_SHOT_DIR PLUME_GR52_ONE_VIEWPORT GTAV_GR52_STRIP GTAV_GR52_SCENE_CACHE GTAV_GR52_BATCH_RESOLVES
unset GTAV_GR52_SERIAL_DRAW GTAV_GR52_SNAPSHOT_SETS GTAV_GR52_SPLIT_PITCH GTAV_GR52_TRANSFER GTAV_GR52_SINGLE_RESOLVE
unset GTAV_GR52_GUEST64 GTAV_GR52_RESOLVE_BOUNDARY GTAV_FLUSH_NEW_FB GTAV_FLUSH_EVERY_DRAW GTAV_FLUSH_EVERY_RESOLVE
case "$mode" in
  control) ;;
  guest64) export GTAV_GR52_GUEST64=1 ;;
  boundary|boundary-depth) export GTAV_GR52_RESOLVE_BOUNDARY=1 ;;
  # Set both flags explicitly so the existing PR 9 binary can run this probe too.
  boundary-mrt|boundary-mrt-depth|boundary-local|boundary-local-depth|boundary-size|boundary-hdr|boundary-hdr-final|boundary-hdr-early|boundary-hdr-detail)
    export GTAV_GR52_RESOLVE_BOUNDARY=1 GTAV_GR52_STRIP=1 GTAV_GR52_GUEST64=1 PLUME_GR52_ONE_VIEWPORT=1
    case "$mode" in boundary-local*|boundary-size|boundary-hdr*) export GTAV_GR52_LOCAL_TEXTURES=1 ;; esac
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
  *) echo "Usage: $0 [direct|direct-fast|direct-bulk|direct-chain|direct-pool|direct-series|control|guest64|boundary|boundary-mrt|boundary-mrt-depth|boundary-local|boundary-local-depth|boundary-size|boundary-hdr|boundary-hdr-final|boundary-hdr-early|boundary-hdr-detail|boundary-strip|boundary-strip64|boundary-strip-vp|boundary-cache|boundary-depth|boundary-batch|guest64-boundary|single|single-transfer|pitch|transfer|snapshot|serial|both]" >&2; exit 2 ;;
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

# The loader opens files lazily. Preserve sidecars and keep the overlay
# alive if the monitor times out while the candidate is still running.
link_corpus() {
  for src in "$SPIRV"/*; do
    [ -f "$src" ] || continue
    [ -e "$overlay/${src##*/}" ] && continue
    set -- "$@" "$src"
    if [ "$#" -ge 128 ]; then
      ln -s "$@" "$overlay/" || return 1
      set --
    fi
  done
  [ "$#" -eq 0 ] || ln -s "$@" "$overlay/"
}

check_digest() {
  echo "$1  $2" | sha256sum -c - || exit 1
}

overlay=
case "$mode" in
  boundary-size|boundary-hdr|boundary-hdr-final|boundary-hdr-early|boundary-hdr-detail)
    here=$(CDPATH= cd "$(dirname "$0")" && pwd) || exit 1
    down=ps_C3525981588539C8.spv
    tone=ps_38FB93E8DA3AC4FB.spv
    final=ps_040C1B12B017260A.spv
    check_digest 711ce00625bce33e55c67a280b9809b10d63d07174467121e5eb5cdf65841e75 "$SPIRV/$down"
    check_digest 71e91a087070211c3d8c0dce4f4a95c88364d48b1fd68a6858f5a877177127de "$SPIRV/$tone"
    check_digest 2dd3d06a1fb13d725ea250a5ae7f9bb1ef44571868039fbecdcae0c8eb4f54ab "$SPIRV/$final"
    if [ "$mode" = boundary-size ]; then
      check_digest 096777ccc1a1084ceb9b021c23071e8b4e0ef39b901c75ebb441ceedc2a89f42 "$here/scene_size/$down"
      check_digest be77c316173264dbb5dc03eebbe673fc97f67fce670957356b5d9933aeb08174 "$here/scene_size/$tone"
    else
      shader=$here/hdr_scene.spv
      if [ "$mode" = boundary-hdr-detail ]; then
        shader=$here/hdr_detail.spv
        check_digest 7ae6dd4f66bfc7247fea11d2920b11e9ec9457ac3c29e181a3edd1ce2711a3cd "$shader"
      else
        check_digest b71c53357be15db4f9e9bd2144ed8b8fad3a1a12e89fcb0472f118103b9baefe "$shader"
      fi
    fi
    overlay=$(mktemp -d /tmp/gr52_scene.XXXXXX) || exit 1
    if [ "$mode" = boundary-size ]; then
      cp "$here/scene_size/$down" "$here/scene_size/$tone" "$overlay/" || exit 1
    else
      target=$tone
      case "$mode" in boundary-hdr-final|boundary-hdr-early|boundary-hdr-detail) target=$final ;; esac
      if [ "$mode" = boundary-hdr-early ] || [ "$mode" = boundary-hdr-detail ]; then
        early=ps_1A4A7DB0275E9875.spv
        [ -s "$SPIRV/$early" ] || { echo "Missing $early" >&2; exit 1; }
        check_digest 8eaa6a9233e6f62ae7cad91e70c1cbb3701c4380c60c8a2b9fbbd9826ad6aff4 "$here/skip_772.spv"
        cp "$here/skip_772.spv" "$overlay/$early" || exit 1
      fi
      cp "$shader" "$overlay/$target" || exit 1
    fi
    link_corpus || exit 1
    SPIRV=$overlay
    echo "[gr52-scene] mode=$mode overlay=$SPIRV"
    ;;
esac

mkdir -p "$USER/B13EBABEBABEBABE" "$BASE/logs"
mountpoint -q "$USER/B13EBABEBABEBABE" 2>/dev/null || mount --bind "$USER/0000000000000000" "$USER/B13EBABEBABEBABE" 2>/dev/null

export MALI_WAYLAND_AFBC=0 LD_LIBRARY_PATH=$CAND MALLOC_ARENA_MAX=1
export GTAV_NATIVE_OFFSCREEN_CAPTURE=1
case "$mode" in
  boundary-local-depth|boundary-size|boundary-hdr|boundary-hdr-final|boundary-hdr-early|boundary-hdr-detail) export GTAV_GR52_STRIP_SHOT_DIR="$CAND/logs/gr52_local_depth/shots" ;;
  boundary-mrt-depth) export GTAV_GR52_STRIP_SHOT_DIR="$CAND/logs/gr52_mrt_depth/shots" ;;
  boundary-local) export GTAV_GR52_STRIP_SHOT_DIR="$CAND/logs/gr52_local/shots" ;;
  boundary-mrt|boundary-strip64) export GTAV_GR52_STRIP_SHOT_DIR="$CAND/logs/gr52_strip64/shots" ;;
  boundary-strip-vp) export GTAV_GR52_STRIP_SHOT_DIR="$CAND/logs/gr52_strip_vp/shots" ;;
esac
export GTAV_NATIVE_NO_MSAA=1 GTAV_NO_SHADER_PRELOAD=1
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/mali.json
export PLUME_NO_PIPELINE_CACHE=1 PLUME_NO_PIPELINE_CACHE_SEED=1
case "$mode" in
  boundary-depth|boundary-mrt-depth|boundary-local-depth|boundary-size|boundary-hdr|boundary-hdr-final|boundary-hdr-early|boundary-hdr-detail) unset GTAV_NATIVE_SKIP_DEPTH_RESOLVES ;;
  *) export GTAV_NATIVE_SKIP_DEPTH_RESOLVES=1 ;;
esac
export GTAV_RESOLVE_TRACE=1
unset GTAV_NATIVE_NO_EVICT
export GTAV_GR52_RESERVE_TARGETS=1
shot=0
if [ -n "$direct" ]; then
  unset GTAV_NATIVE_OFFSCREEN_CAPTURE GTAV_GR52_STRIP GTAV_GR52_STRIP_SHOT_DIR
  unset GTAV_RESOLVE_TRACE GTAV_SHADER_TRACE GTAV_NATIVE_SHOT_DIR GTAV_TRACE_DRAWS
  export GTAV_GR52_TIMING=1
  case "$direct" in
    direct-fast|direct-bulk|direct-chain|direct-pool|direct-series)
      export GTAV_GR52_BATCH_RESOLVES=1 GTAV_GR52_TRANSFER=1 ;;
  esac
  case "$direct" in direct-bulk|direct-chain|direct-pool|direct-series) export GTAV_GR52_BULK_SETS=1 ;; esac
  case "$direct" in direct-chain|direct-pool|direct-series) export GTAV_GR52_CHAIN=1 ;; esac
  case "$direct" in direct-pool|direct-series) export GTAV_GR52_POOL_SETS=1 ;; esac
  if [ "$direct" = direct-series ]; then export GTAV_GR52_SERIES=1; fi
  export SWAYSOCK=${SWAYSOCK:-$XDG_RUNTIME_DIR/sway-ipc.0.sock}
  if [ ! -S "$SWAYSOCK" ]; then
    for sock in "$XDG_RUNTIME_DIR"/sway-ipc.*.sock; do
      if [ -S "$sock" ]; then SWAYSOCK=$sock; break; fi
    done
  fi
  swaymsg -t get_version >/dev/null || exit 1
  mode=$direct
  shot=1
fi
cd "$CAND" || exit 1
RUN=$BASE/logs/gr52_guard_${mode}_$(date +%Y%m%d_%H%M%S)_$$
F=$RUN.log
E=$RUN.err
echo "mode=$mode spirv=$SPIRV log=$F stderr=$E"
mkdir -p "$CAND/logs" || exit 1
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
if [ -n "$direct" ]; then
  # Arch-R can miss the Wayland window when the launch PID is part of the selector.
  restore_game() {
    if swaymsg -rt get_workspaces | tr -d '[:space:]' | sed 's/},{/}\\n{/g' |
        grep -F '"name":"gr52-game"' | grep -q '"focused":true'; then
      swaymsg workspace number 1 >/dev/null || :
    fi
    if ! kill -0 "$P" 2>/dev/null; then
      rm -f "$overlay"/*
      rmdir "$overlay"
    fi
  }
  trap restore_game EXIT
  trap 'kill -TERM "$P" 2>/dev/null || :; wait "$P" || :; exit 130' INT TERM HUP
  match="[app_id=\"^gtav_fast_candidate$\" title=\"^GTA V$\"]"
  n=0
  while kill -0 "$P" 2>/dev/null; do
    if swaymsg "$match move container to workspace gr52-game" >/dev/null 2>&1; then
      swaymsg workspace gr52-game && swaymsg "$match focus, fullscreen enable" ||
        echo "Check Sway focus for GTA V" >&2
      break
    fi
    n=$((n+1))
    if [ "$n" -ge 90 ]; then echo "GTA V window not found; inspect swaymsg -t get_tree" >&2; break; fi
    sleep 1
  done
  wait "$P"
  exit $?
fi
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
if [ -n "$overlay" ] && ! kill -0 "$P" 2>/dev/null; then
  rm -f "$overlay"/*
  rmdir "$overlay"
fi
echo TRIM_DONE
