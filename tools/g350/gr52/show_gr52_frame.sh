#!/bin/sh
# Display one existing capture on Arch-R without starting Vulkan or stopping ES.
set -eu
file=${1:-/storage/roms/gtav/runtime_candidate27/logs/gr52_local_depth/shots/native_001856.ppm}
duration=${2:-20}
case "$duration" in ''|*[!0-9]*) echo "Expected seconds" >&2; exit 2 ;; esac
[ "$duration" -gt 0 ] && [ "$duration" -le 300 ] || exit 2
[ -r "$file" ] || { echo "Missing capture $file" >&2; exit 1; }
case "$file" in /*) ;; *) file=$PWD/$file ;; esac
export XDG_RUNTIME_DIR=${GR52_RUNTIME_DIR:-/var/run/0-runtime-dir}
export WAYLAND_DISPLAY=${GR52_DISPLAY:-wayland-1}
export SWAYSOCK=${GR52_SWAYSOCK:-$XDG_RUNTIME_DIR/sway-ipc.0.sock}
if [ ! -S "$SWAYSOCK" ]; then
  for sock in "$XDG_RUNTIME_DIR"/sway-ipc.*.sock; do
    if [ -S "$sock" ]; then SWAYSOCK=$sock; break; fi
  done
fi
echo "file=$file display=$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY ipc=$SWAYSOCK"
[ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ] && [ -S "$SWAYSOCK" ] ||
  { echo "Missing Wayland or Sway socket" >&2; ls -l "$XDG_RUNTIME_DIR"; exit 1; }
command -v swaymsg >/dev/null || { echo "Missing swaymsg" >&2; exit 1; }
swaymsg -t get_version >/dev/null
export SDL_VIDEODRIVER=wayland
if command -v swayimg >/dev/null; then
  set -- swayimg -f "$file"
elif command -v mpv >/dev/null; then
  set -- mpv --no-config --vo=wlshm --fs --image-display-duration=inf "$file"
elif command -v ffplay >/dev/null; then
  set -- ffplay -hide_banner -loglevel error -fs -loop 1 -i "$file"
else
  echo "No swayimg, mpv or ffplay. Available display tools:" >&2
  ls /usr/bin | grep -Ei 'sway|wayland|image|viewer|gtk|sdl' >&2 || :
  exit 1
fi
echo "viewer=$1 seconds=$duration"
ws=gr52-preview-$$
pid=
cleanup() {
  if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || :; wait "$pid" 2>/dev/null || :; fi
  # Sway returns a flat list of workspace objects with a nested rect.
  # Only restore focus if the user hasn't switched away during the preview.
  if swaymsg -rt get_workspaces | tr -d '[:space:]' | sed 's/},{/}\n{/g' |
      grep -F "\"name\":\"$ws\"" | grep -q '"focused":true'; then
    swaymsg workspace back_and_forth >/dev/null || :
  fi
}
trap cleanup EXIT
trap 'exit 130' INT HUP TERM
swaymsg workspace "$ws" >/dev/null
"$@" &
pid=$!
while [ "$duration" -gt 0 ]; do
  if ! kill -0 "$pid" 2>/dev/null; then
    status=0
    wait "$pid" || status=$?
    pid=
    echo "Viewer exited with status $status"
    exit "$status"
  fi
  sleep 1
  duration=$((duration-1))
done
