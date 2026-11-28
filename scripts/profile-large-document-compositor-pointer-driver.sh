#!/usr/bin/env bash
set -Eeuo pipefail

EDITOR_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
WORKSPACE_ROOT="$(cd -- "$EDITOR_ROOT/.." && pwd -P)"
source "$WORKSPACE_ROOT/scripts/workspace-paths.sh"
BUILD_ROOT="$(workspace_build_root "$WORKSPACE_ROOT")"
EDITOR="${PLAINROOT_EDITOR_BINARY:-${PLAINROOT_EDITOR_BIN:-$BUILD_ROOT/plainroot-editor/plainroot-editor}}"
HELPER="${PLAINROOT_EDITOR_VIRTUAL_POINTER_HELPER:-$BUILD_ROOT/plainroot-editor/plainroot-editor-virtual-pointer}"
POINTER_SOCKET="${PLAINROOT_EDITOR_VIRTUAL_POINTER_SOCKET:-}"
TIMEOUT_SECONDS="${PLAINROOT_EDITOR_VIRTUAL_POINTER_TIMEOUT_SECONDS:-300}"

if (($# != 1)); then
  printf 'Usage: %s FIXTURE\n' "${0##*/}" >&2
  exit 2
fi
fixture=$1
wayland_socket="${WAYLAND_DISPLAY:-}"
if [[ "$wayland_socket" != /* ]]; then
  wayland_socket="${XDG_RUNTIME_DIR:-}/${wayland_socket}"
fi
runtime_realpath=$(realpath -e -- "${XDG_RUNTIME_DIR:-/nonexistent}" 2>/dev/null || true)
wayland_socket_realpath=$(realpath -e -- "$wayland_socket" 2>/dev/null || true)
pointer_socket_realpath=''
if [[ -n "$POINTER_SOCKET" ]]; then
  pointer_socket_realpath=$(realpath -e -- "$POINTER_SOCKET" 2>/dev/null || true)
fi
if [[ "$EDITOR" != /* ]]; then
  EDITOR="$WORKSPACE_ROOT/$EDITOR"
fi
if [[ "$HELPER" != /* ]]; then
  HELPER="$WORKSPACE_ROOT/$HELPER"
fi
if [[ -z "${PLAINROOT_DEBUG_SESSION_LOG:-}" ||
      -z "${PLAINROOT_DEBUG_SESSION_RUNTIME_DIR:-}" ||
      "${XDG_RUNTIME_DIR:-}" != "$PLAINROOT_DEBUG_SESSION_RUNTIME_DIR" ||
      -z "${HYPRLAND_INSTANCE_SIGNATURE:-}" ||
      ! "${HYPRLAND_INSTANCE_SIGNATURE:-}" =~ ^[A-Za-z0-9_]+$ ||
      ! -S "$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/.socket.sock" ||
      -z "$runtime_realpath" || -z "$wayland_socket_realpath" ||
      "${wayland_socket_realpath%/*}" != "$runtime_realpath" ||
      ! -S "$wayland_socket_realpath" ||
      ( -n "$POINTER_SOCKET" &&
        ( -z "$pointer_socket_realpath" ||
          "${pointer_socket_realpath%/*}" != "$runtime_realpath" ||
          ! -S "$pointer_socket_realpath" ) ) ]]; then
  printf 'error: run this driver only inside its isolated nested debug session\n' >&2
  exit 2
fi
if [[ ! -x "$EDITOR" || ! -x "$HELPER" || ! -f "$fixture" ]]; then
  printf 'error: editor, virtual-pointer helper, or fixture is unavailable\n' >&2
  exit 2
fi
if [[ ! "$TIMEOUT_SECONDS" =~ ^[1-9][0-9]*$ ]]; then
  printf 'error: virtual-pointer timeout must be a positive number of seconds\n' >&2
  exit 2
fi
if ! command -v hyprctl >/dev/null 2>&1; then
  printf 'error: hyprctl is required to locate the nested editor window\n' >&2
  exit 2
fi

editor_log="$XDG_RUNTIME_DIR/plainroot-editor-compositor-pointer-$$.log"
editor_log_pipe="$editor_log.pipe"
editor_pid=''
tee_pid=''
profile_target_pid_file="${PLAINROOT_EDITOR_PROFILE_TARGET_PID_FILE:-}"
cleanup() {
  if [[ -n "$editor_pid" ]] && kill -0 "$editor_pid" 2>/dev/null; then
    kill -TERM "$editor_pid" 2>/dev/null || true
    wait "$editor_pid" 2>/dev/null || true
  fi
  if [[ -n "$tee_pid" ]] && kill -0 "$tee_pid" 2>/dev/null; then
    kill -TERM "$tee_pid" 2>/dev/null || true
    wait "$tee_pid" 2>/dev/null || true
  fi
  if [[ -n "$profile_target_pid_file" ]]; then
    rm -f -- "$profile_target_pid_file"
  fi
  rm -f -- "$editor_log" "$editor_log_pipe"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

mkfifo -- "$editor_log_pipe"
tee -- "$editor_log" <"$editor_log_pipe" &
tee_pid=$!
"$EDITOR" "$fixture" >"$editor_log_pipe" 2>&1 &
editor_pid=$!
if [[ -n "$profile_target_pid_file" ]]; then
  printf '%s\n' "$editor_pid" >"$profile_target_pid_file"
fi
wait_for_ready_line() {
  local marker=$1
  local ready=0
  for ((attempt = 0; attempt < TIMEOUT_SECONDS * 10; ++attempt)); do
    if rg -q -F "$marker" "$editor_log"; then
      ready=1
      break
    fi
    if ! kill -0 "$editor_pid" 2>/dev/null; then
      cat -- "$editor_log" >&2
      printf 'error: editor exited before pointer target %s was ready\n' \
        "$marker" >&2
      exit 1
    fi
    sleep 0.1
  done
  if ((ready == 0)); then
    cat -- "$editor_log" >&2
    printf 'error: timed out waiting for pointer target %s\n' "$marker" >&2
    exit 1
  fi
  rg -m 1 -F "$marker" "$editor_log"
}

send_click_for_target() {
  local marker=$1
  local ready_line
  local client_json
  local monitor_json
  local geometry
  local x y width height
  ready_line=$(wait_for_ready_line "$marker")
  client_json=$(hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" -j clients)
  monitor_json=$(hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" -j monitors)
  geometry=$(python3 - "$editor_pid" "$ready_line" "$client_json" "$monitor_json" <<'PY'
import json
import sys

pid = int(sys.argv[1])
fields = dict(
    field.split("=", 1)
    for field in sys.argv[2].split()
    if "=" in field
)
local_x = float(fields["local_x"])
local_y = float(fields["local_y"])
clients = json.loads(sys.argv[3])
monitors = json.loads(sys.argv[4])
windows = [client for client in clients if int(client.get("pid", -1)) == pid]
focused_monitors = [monitor for monitor in monitors if monitor.get("focused")]
if len(windows) != 1 or len(monitors) != 1 or len(focused_monitors) != 1:
    raise SystemExit(
        f"expected one editor window and one monitor; windows={len(windows)} "
        f"monitors={len(monitors)} focused={len(focused_monitors)}"
    )
window = windows[0]
monitor = focused_monitors[0]
at = window.get("at")
if not isinstance(at, list) or len(at) != 2:
    raise SystemExit("Hyprland did not report the editor window position")
width = int(monitor["width"])
height = int(monitor["height"])
x = round(float(at[0]) + local_x - float(monitor.get("x", 0)))
y = round(float(at[1]) + local_y - float(monitor.get("y", 0)))
if not (0 <= x < width and 0 <= y < height):
    raise SystemExit(
        f"editor pointer target lies outside the focused output: "
        f"point={x},{y} extent={width}x{height}"
    )
print(x, y, width, height)
PY
)
  read -r x y width height <<<"$geometry"
  printf 'Sending nested compositor pointer click for %s at %s,%s on %sx%s\n' \
    "$marker" "$x" "$y" "$width" "$height"
  if [[ -n "$POINTER_SOCKET" ]]; then
    python3 - "$pointer_socket_realpath" "$x" "$y" "$width" "$height" <<'PY'
import socket
import sys

path, x, y, width, height = sys.argv[1:]
with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
    client.settimeout(10)
    client.connect(path)
    client.sendall(f"{x} {y} {width} {height}\n".encode("ascii"))
    response = client.recv(32)
if response != b"ok\n":
    raise SystemExit(f"error: persistent pointer server rejected the click: {response!r}")
print(f"virtual pointer click sent at {x},{y} on {width}x{height} output")
PY
  else
    "$HELPER" "$x" "$y" "$width" "$height"
  fi
}

send_drag_for_target() {
  local marker=$1
  if [[ -z "$pointer_socket_realpath" ]]; then
    printf 'error: pointer drag profile requires the persistent pointer server\n' >&2
    exit 1
  fi
  local ready_line
  local client_json
  local monitor_json
  local geometry
  local start_x start_y end_x end_y width height
  ready_line=$(wait_for_ready_line "$marker")
  client_json=$(hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" -j clients)
  monitor_json=$(hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" -j monitors)
  geometry=$(python3 - "$editor_pid" "$ready_line" "$client_json" "$monitor_json" <<'PY'
import json
import sys

pid = int(sys.argv[1])
fields = dict(
    field.split("=", 1)
    for field in sys.argv[2].split()
    if "=" in field
)
start_local_x = float(fields["start_x"])
start_local_y = float(fields["start_y"])
target_local_x = float(fields["target_x"])
target_local_y = float(fields["target_y"])
clients = json.loads(sys.argv[3])
monitors = json.loads(sys.argv[4])
windows = [client for client in clients if int(client.get("pid", -1)) == pid]
focused_monitors = [monitor for monitor in monitors if monitor.get("focused")]
if len(windows) != 1 or len(monitors) != 1 or len(focused_monitors) != 1:
    raise SystemExit(
        f"expected one editor window and one monitor; windows={len(windows)} "
        f"monitors={len(monitors)} focused={len(focused_monitors)}"
    )
window = windows[0]
monitor = focused_monitors[0]
at = window.get("at")
if not isinstance(at, list) or len(at) != 2:
    raise SystemExit("Hyprland did not report the editor window position")
width = int(monitor["width"])
height = int(monitor["height"])
monitor_x = float(monitor.get("x", 0))
monitor_y = float(monitor.get("y", 0))
window_x = float(at[0])
window_y = float(at[1])
start_x = round(window_x + start_local_x - monitor_x)
start_y = round(window_y + start_local_y - monitor_y)
end_x = round(window_x + target_local_x - monitor_x)
end_y = round(window_y + target_local_y - monitor_y)
if not all(0 <= x < width and 0 <= y < height
           for x, y in ((start_x, start_y), (end_x, end_y))):
    raise SystemExit(
        f"editor drag target lies outside the focused output: "
        f"from={start_x},{start_y} to={end_x},{end_y} extent={width}x{height}"
    )
print(start_x, start_y, end_x, end_y, width, height)
PY
)
  read -r start_x start_y end_x end_y width height <<<"$geometry"
  printf 'Sending nested compositor pointer drag for %s from %s,%s to %s,%s on %sx%s\n' \
    "$marker" "$start_x" "$start_y" "$end_x" "$end_y" "$width" "$height"
  python3 - "$pointer_socket_realpath" "$start_x" "$start_y" "$end_x" \
    "$end_y" "$width" "$height" <<'PY'
import socket
import sys

path, start_x, start_y, end_x, end_y, width, height = sys.argv[1:]
request = f"drag {start_x} {start_y} {end_x} {end_y} {width} {height}\n"
with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
    client.settimeout(10)
    client.connect(path)
    client.sendall(request.encode("ascii"))
    response = client.recv(32)
if response != b"ok\n":
    raise SystemExit(f"error: persistent pointer server rejected drag: {response!r}")
print(f"virtual pointer drag sent from {start_x},{start_y} to {end_x},{end_y}")
PY
}

if [[ "${PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_SEEK_INPUT:-}" == "compositor" ]]; then
  send_click_for_target 'compositor-slider-pointer-ready'
fi
send_click_for_target 'compositor-pointer-ready'
if [[ "${PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_POINTER_DRAG:-}" == "1" ]]; then
  send_drag_for_target 'compositor-pointer-drag-ready'
fi

editor_status=0
wait "$editor_pid" || editor_status=$?
editor_pid=''
tee_status=0
wait "$tee_pid" || tee_status=$?
tee_pid=''
if ((editor_status != 0 || tee_status != 0)); then
  printf 'error: editor profile child failed (editor=%u log-forwarder=%u)\n' \
    "$editor_status" "$tee_status" >&2
  exit 1
fi
exit 0
