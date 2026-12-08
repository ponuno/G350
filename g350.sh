#!/bin/sh
set -eu

fail() {
    printf '%s\n' "$*" >&2
    exit 1
}

use_driver() {
    if [ -n "${GTAV_VULKAN_ICD:-}" ]; then
        [ -r "$GTAV_VULKAN_ICD" ] || fail "Cannot read Vulkan ICD: $GTAV_VULKAN_ICD"
        export VK_DRIVER_FILES="$GTAV_VULKAN_ICD"
        export VK_ICD_FILENAMES="$GTAV_VULKAN_ICD"
    fi
}

probe() {
    printf '\n-- OS and CPU --\n'
    uname -a
    [ ! -r /etc/os-release ] || cat /etc/os-release
    getconf GNU_LIBC_VERSION 2>/dev/null || true
    grep -m 1 '^Features' /proc/cpuinfo || true
    printf '\n-- Memory and session --\n'
    grep -E '^(MemTotal|MemAvailable|SwapTotal|SwapFree):' /proc/meminfo
    df -h /dev/shm .
    printf 'XDG_RUNTIME_DIR=%s\nWAYLAND_DISPLAY=%s\n' "${XDG_RUNTIME_DIR:-}" "${WAYLAND_DISPLAY:-}"
    ls -l /dev/dri /dev/mali0 2>/dev/null || true
    printf '\n-- Vulkan ICDs --\n'
    for icd in /usr/share/vulkan/icd.d/*.json /etc/vulkan/icd.d/*.json /storage/.config/vulkan/icd.d/*.json; do
        [ ! -f "$icd" ] || printf '%s\n' "$icd"
    done
    printf 'VK_DRIVER_FILES=%s\nVK_ICD_FILENAMES=%s\n' "${VK_DRIVER_FILES:-}" "${VK_ICD_FILENAMES:-}"
    command -v vulkaninfo >/dev/null || fail "vulkaninfo is unavailable. Use the same Vulkan tools as for vkcube."
    printf '\n-- Vulkan devices and Wayland support --\n'
    vulkaninfo --summary
    printf '\n-- Features and limits by device --\n'
    report=$(mktemp)
    trap 'rm -f -- "$report"' EXIT
    vulkaninfo > "$report"
    awk '/^GPU[[:space:]]*[0-9]+:/ || /VK_KHR_wayland_surface|VK_KHR_swapchain|VK_EXT_memory_budget|deviceName|deviceType|driverName|apiVersion|textureCompression(BC|ETC2|ASTC_LDR)|geometryShader|shaderInt(16|64)|sampleRateShading|sparseBinding|synchronization2|dynamicRendering|samplerAnisotropy|descriptorIndexing|descriptorBindingPartiallyBound|shaderSampledImageArrayNonUniformIndexing|runtimeDescriptorArray|maxPerStageDescriptorSampledImages|maxDescriptorSetSampledImages|maxUniformBufferRange|heap(Budget|Usage)/ {print}' "$report"
}

launch() {
    [ "$#" -ge 2 ] || fail 'Usage: sh g350.sh run RUNTIME_DIR DATA_DIR [runtime arguments]'
    [ "$(uname -m)" = aarch64 ] || fail 'The port runtime requires an AArch64 ROCKNIX system.'
    runtime=$(cd "$1" && pwd) || fail "Missing runtime directory: $1"
    data=$(cd "$2" && pwd) || fail "Missing data directory: $2"
    shift 2
    [ -x "$runtime/gtav_fast" ] || fail "Missing executable: $runtime/gtav_fast"
    [ -s "$runtime/gtav_game.so" ] || fail "Build gtav_game.so from your Xbox 360 copy before launching."
    [ -d "$data/spirv" ] || fail "Missing precompiled shaders: $data/spirv"
    [ -f "$data/game/default.xex" ] || fail "Missing Disc 2 executable: $data/game/default.xex"
    [ -f "$data/game/default.xexp" ] || fail "Missing TU27 executable patch: $data/game/default.xexp"
    [ -f "$data/update/update.rpf" ] || fail "Missing TU27 update archive: $data/update/update.rpf"
    [ -d "$data/user" ] || fail "Missing user directory with Disc 1 content: $data/user"
    [ -n "${WAYLAND_DISPLAY:-}" ] || fail 'Run inside the ROCKNIX Sway session or export its WAYLAND_DISPLAY.'
    case "$WAYLAND_DISPLAY" in
        /*) socket=$WAYLAND_DISPLAY ;;
        *) socket=${XDG_RUNTIME_DIR:?Set the ROCKNIX Sway XDG_RUNTIME_DIR}/$WAYLAND_DISPLAY ;;
    esac
    [ -S "$socket" ] || fail "Wayland socket is unavailable: $socket"

    mkdir -p "$data/logs"
    cd "$runtime"
    export SDL_VIDEO_DRIVER=wayland
    export VK_IMPLICIT_LAYER_PATH="$runtime/vulkan/implicit_layer.d"
    export LD_LIBRARY_PATH="$runtime${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    export GTAV_IGNORE_SETTINGS=1
    exec ./gtav_fast \
        --game_data_root="$data/game" --update_data_root="$data/update" --user_data_root="$data/user" \
        --gpu_plugin=xenos --headless=true --gtav_native=on --gpu_skip_rendering=true \
        --vulkan_skip_rendering_small_shared_memory=true --vulkan_require_fill_mode_non_solid=false \
        --gpu_skip_rendering_lag_ms=6 \
        --vulkan_device="${GTAV_VULKAN_DEVICE:-0}" --vsync=false --gtav_native_vsync=true \
        --gtav_native_render_scale=0.5 --gtav_native_texture_budget_mb=96 \
        --gtav_native_texture_max_dim=128 \
        --gtav_native_buffer_budget_mb=32 --gtav_native_spirv_dir="$data/spirv" \
        --gtav_native_compile=false --gtav_native_save_missing_shaders=true --gtav_native_stats=true --gtav_fps_limit=30 --log_level=info \
        --log_file="$data/logs/gtav.log" --log_max_file_size_mb=16 --log_max_files=2 "$@"
}

case "${1:-}" in
    probe) use_driver; probe ;;
    run) shift; use_driver; launch "$@" ;;
    *) fail 'Usage: sh g350.sh probe | sh g350.sh run RUNTIME_DIR DATA_DIR [runtime arguments]' ;;
esac
