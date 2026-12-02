#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 1 ]]; then
  printf 'Usage: %s MESON_BUILD_DIR\n' "${0##*/}" >&2
  exit 2
fi
build_dir="$(realpath "$1")"
probe="$build_dir/plainroot-gfx-vulkan-shape-render-tests"
test -x "$probe"

run_dir="$(mktemp -d "${TMPDIR:-/tmp}/pr-vulkan-wsi.XXXXXXXX")"
printf 'Vulkan and Weston logs are in %s\n' "$run_dir"
export XDG_RUNTIME_DIR="$run_dir"
export PLAINROOT_GFX_VULKAN_SHADER_DIR="$build_dir/shaders"
initial_pid= replacement_pid= probe_pid=
cleanup() {
  for pid in "$probe_pid" "$initial_pid" "$replacement_pid"; do
    if [[ -n "$pid" ]]; then kill "$pid" 2>/dev/null || true; fi
  done
}
trap cleanup EXIT

start_compositor() {
  weston --backend=headless --renderer=gl --shell=kiosk --fake-seat \
    --width=800 --height=600 --socket="$1" --idle-time=0 --no-config \
    --log="$run_dir/$1.log" &
  compositor_pid=$!
  for _ in {1..100}; do
    if [[ -S "$run_dir/$1" ]]; then return; fi
    kill -0 "$compositor_pid" 2>/dev/null || break
    sleep 0.08
  done
  cat "$run_dir/$1.log" >&2
  return 1
}
start_compositor initial
initial_pid=$compositor_pid
start_compositor replacement
replacement_pid=$compositor_pid

WAYLAND_DISPLAY=initial timeout 35s "$probe" native-disconnect replacement "$run_dir/ready" \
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
