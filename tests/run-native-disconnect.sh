#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 1 || $# -gt 2 ]]; then
  printf 'Usage: %s MESON_BUILD_DIR [weston|labwc]\n' "${0##*/}" >&2
  exit 2
fi
compositor=${2:-weston}
case "$compositor" in
  weston|labwc) ;;
  *) printf 'Unsupported compositor: %s\n' "$compositor" >&2; exit 2 ;;
esac
if ! command -v "$compositor" >/dev/null; then
  printf 'Compositor is missing from PATH: %s\n' "$compositor" >&2
  exit 2
fi
build_dir="$(realpath "$1")"
probe="$build_dir/plainroot-gfx-vulkan-shape-render-tests"
test -x "$probe"

run_dir="$(mktemp -d "${TMPDIR:-/tmp}/pr-vulkan-wsi.XXXXXXXX")"
printf 'Vulkan and %s logs are in %s\n' "$compositor" "$run_dir"
mkdir -p "$run_dir"/{config,data,cache,state}
export XDG_RUNTIME_DIR="$run_dir"
export XDG_CONFIG_HOME="$run_dir/config" XDG_DATA_HOME="$run_dir/data"
export XDG_CACHE_HOME="$run_dir/cache" XDG_STATE_HOME="$run_dir/state"
export PLAINROOT_GFX_VULKAN_SHADER_DIR="${PLAINROOT_GFX_VULKAN_SHADER_DIR:-$build_dir/shaders}"
unset WAYLAND_DISPLAY WAYLAND_SOCKET DISPLAY HYPRLAND_INSTANCE_SIGNATURE
initial_pid= replacement_pid= probe_pid=
cleanup() {
  local pid
  for pid in "$probe_pid" "$initial_pid" "$replacement_pid"; do
    if [[ -n "$pid" ]]; then
      kill "$pid" 2>/dev/null || true
      wait "$pid" 2>/dev/null || true
    fi
  done
}
trap cleanup EXIT

start_compositor() {
  local socket=$1 pid_var=$2
  if [[ "$compositor" == weston ]]; then
    weston --backend=headless --renderer=gl --shell=kiosk --fake-seat \
      --width=800 --height=600 --socket="$socket" --idle-time=0 --no-config \
      --log="$run_dir/$socket.log" &
  else
    WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER="${WLR_RENDERER:-gles2}" \
      labwc -C "$XDG_CONFIG_HOME" -d >"$run_dir/$socket.log" 2>&1 &
  fi
  printf -v "$pid_var" '%s' "$!"
  for _ in {1..100}; do
    if [[ -S "$run_dir/$socket" ]]; then return; fi
    kill -0 "${!pid_var}" 2>/dev/null || break
    sleep 0.08
  done
  cat "$run_dir/$socket.log" >&2
  return 1
}
start_compositor wayland-0 initial_pid
start_compositor wayland-1 replacement_pid

WAYLAND_DISPLAY=wayland-0 timeout 35s "$probe" native-disconnect wayland-1 "$run_dir/ready" \
  > "$run_dir/probe.log" 2>&1 &
probe_pid=$!
for _ in {1..140}; do
  if grep -q '^SURFACE_PRESENTED_BEFORE_LOSS' "$run_dir/probe.log"; then break; fi
  kill -0 "$probe_pid" 2>/dev/null || break
  sleep 0.08
done
if ! grep -q '^SURFACE_PRESENTED_BEFORE_LOSS' "$run_dir/probe.log"; then
  tail -30 "$run_dir/probe.log" >&2
  exit 1
fi
kill "$initial_pid"
wait "$initial_pid" || true
initial_pid=
touch "$run_dir/ready"
status=0
wait "$probe_pid" || status=$?
probe_pid=
if [[ "$status" -ne 0 ]]; then
  tail -30 "$run_dir/probe.log" >&2
  exit "$status"
fi
grep -E '^(SURFACE_PRESENTED|VULKAN_REQUESTED_RECONCILIATION)' "$run_dir/probe.log"
grep -q '^SURFACE_PRESENTED_AFTER_REPLACEMENT' "$run_dir/probe.log"
