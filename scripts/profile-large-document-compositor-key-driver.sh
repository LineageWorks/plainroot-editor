#!/usr/bin/env bash
set -Eeuo pipefail

EDITOR_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
WORKSPACE_ROOT="$(cd -- "$EDITOR_ROOT/.." && pwd -P)"
source "$WORKSPACE_ROOT/scripts/workspace-paths.sh"
BUILD_ROOT="$(workspace_build_root "$WORKSPACE_ROOT")"
EDITOR="${PLAINROOT_EDITOR_BINARY:-${PLAINROOT_EDITOR_BIN:-$BUILD_ROOT/plainroot-editor/plainroot-editor}}"
TIMEOUT_SECONDS="${PLAINROOT_EDITOR_COMPOSITOR_KEY_TIMEOUT_SECONDS:-300}"
PRESENTATION_TIMEOUT_SECONDS="${PLAINROOT_EDITOR_PRESENTATION_TIMEOUT_SECONDS:-5}"
TARGET_PID_FILE="${PLAINROOT_EDITOR_PROFILE_TARGET_PID_FILE:-}"

if (($# != 1)); then
  printf 'Usage: %s FIXTURE\n' "${0##*/}" >&2
  exit 2
fi
fixture=$1
if [[ "$EDITOR" != /* ]]; then
  EDITOR="$WORKSPACE_ROOT/$EDITOR"
fi
runtime_dir=${XDG_RUNTIME_DIR:-}
runtime_realpath=$(realpath -e -- "$runtime_dir" 2>/dev/null || true)
wayland_socket=${WAYLAND_DISPLAY:-}
if [[ "$wayland_socket" != /* ]]; then
  wayland_socket="$runtime_dir/$wayland_socket"
fi
wayland_socket_realpath=$(realpath -e -- "$wayland_socket" 2>/dev/null || true)
signature=${HYPRLAND_INSTANCE_SIGNATURE:-}
hypr_socket="$runtime_dir/hypr/$signature/.socket.sock"

if [[ -z "${PLAINROOT_DEBUG_SESSION_LOG:-}" ||
      -z "${PLAINROOT_DEBUG_SESSION_RUNTIME_DIR:-}" ||
      "$runtime_dir" != "$PLAINROOT_DEBUG_SESSION_RUNTIME_DIR" ||
      ! "$signature" =~ ^[A-Za-z0-9_]+$ || ! -S "$hypr_socket" ||
      -z "$runtime_realpath" || -z "$wayland_socket_realpath" ||
      "${wayland_socket_realpath%/*}" != "$runtime_realpath" ||
      ! -S "$wayland_socket_realpath" ]]; then
  printf 'error: run this driver only inside its isolated nested debug session\n' >&2
  exit 2
fi
if [[ ! -x "$EDITOR" || ! -f "$fixture" ]]; then
  printf 'error: editor executable or fixture is unavailable\n' >&2
  exit 2
fi
if [[ ! "$TIMEOUT_SECONDS" =~ ^[1-9][0-9]*$ ]]; then
  printf 'error: compositor-key timeout must be a positive number of seconds\n' >&2
  exit 2
fi
if [[ ! "$PRESENTATION_TIMEOUT_SECONDS" =~ ^[1-9][0-9]*$ ]]; then
  printf 'error: presentation timeout must be a positive number of seconds\n' >&2
  exit 2
fi
if ! command -v hyprctl >/dev/null 2>&1; then
  printf 'error: hyprctl is required to route a key through the nested compositor\n' >&2
  exit 2
fi

editor_log="$runtime_dir/plainroot-editor-compositor-key-$$.log"
editor_log_pipe="$editor_log.pipe"
editor_pid=''
tee_pid=''
cleanup() {
  if [[ -n "$editor_pid" ]] && kill -0 "$editor_pid" 2>/dev/null; then
    kill -TERM "$editor_pid" 2>/dev/null || true
    wait "$editor_pid" 2>/dev/null || true
  fi
  if [[ -n "$tee_pid" ]] && kill -0 "$tee_pid" 2>/dev/null; then
    kill -TERM "$tee_pid" 2>/dev/null || true
    wait "$tee_pid" 2>/dev/null || true
  fi
  if [[ -n "$TARGET_PID_FILE" ]]; then
    rm -f -- "$TARGET_PID_FILE"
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
if [[ -n "$TARGET_PID_FILE" ]]; then
  printf '%s\n' "$editor_pid" >"$TARGET_PID_FILE"
fi

wait_for_marker() {
  local marker=$1
  local timeout_seconds=${2:-$TIMEOUT_SECONDS}
  local timeout_attempts=$((10#$timeout_seconds * 10))
  local presentation_timeout_attempts=$((10#$PRESENTATION_TIMEOUT_SECONDS * 10))
  local pending_presentation_line=''
  local pending_presentation_attempts=0
  for ((attempt = 0; attempt < timeout_attempts; ++attempt)); do
    local wait_record
    wait_record=$(rg -n 'op=line-window-presentation-wait step=' \
      "$editor_log" | tail -n 1 || true)
    if [[ -n "$wait_record" ]]; then
      local wait_line wait_step presented_record presented_line
      wait_line=${wait_record%%:*}
      wait_step=$(sed -n 's/.* step=\([^ ]*\).*/\1/p' <<<"$wait_record")
      presented_record=$(rg -n -F \
        "op=line-window-presented step=$wait_step " "$editor_log" \
        | tail -n 1 || true)
      presented_line=${presented_record%%:*}
      if [[ "$presented_line" =~ ^[0-9]+$ ]] &&
          ((presented_line > wait_line)); then
        pending_presentation_line=''
        pending_presentation_attempts=0
      elif [[ "$wait_line" != "$pending_presentation_line" ]]; then
        pending_presentation_line=$wait_line
        pending_presentation_attempts=0
      else
        pending_presentation_attempts=$((pending_presentation_attempts + 1))
      fi
      if ((pending_presentation_attempts >= presentation_timeout_attempts)); then
        tail -n 80 "$editor_log" >&2
        printf 'error: timed out after %s seconds waiting for presentation feedback: step=%s\n' \
          "$PRESENTATION_TIMEOUT_SECONDS" "$wait_step" >&2
        return 1
      fi
    fi
    if rg -q -F "$marker" "$editor_log"; then
      rg -m 1 -F "$marker" "$editor_log"
      return 0
    fi
    if ! kill -0 "$editor_pid" 2>/dev/null; then
      cat -- "$editor_log" >&2
      printf 'error: editor exited before profile marker %s\n' "$marker" >&2
      return 1
    fi
    sleep 0.1
  done
  cat -- "$editor_log" >&2
  printf 'error: timed out after %s seconds waiting for profile marker %s\n' \
    "$timeout_seconds" "$marker" >&2
  return 1
}

ready_line=$(wait_for_marker 'op=line-window-compositor-key-ready')
key=$(sed -n 's/.* key=\(left\|right\) .*/\1/p' <<<"$ready_line")
if [[ "$key" != left && "$key" != right ]]; then
  printf 'error: profile requested an unsupported compositor key: %s\n' \
    "$ready_line" >&2
  exit 1
fi

clients_json=$(hyprctl --instance "$signature" -j clients)
if ! python3 - "$clients_json" "$editor_pid" <<'PY'
import json
import sys

clients = json.loads(sys.argv[1])
pid = int(sys.argv[2])
matches = [client for client in clients if int(client.get("pid", -1)) == pid]
if len(matches) != 1:
    raise SystemExit(
        f"expected one nested editor window for pid {pid}, found {len(matches)}"
    )
PY
then
  exit 1
fi

printf 'Routing nested compositor key %s to editor pid %s\n' "$key" "$editor_pid"
dispatch_result=$(hyprctl --instance "$signature" eval \
  "hl.dispatch(hl.dsp.send_shortcut({ mods = '', key = '$key', window = 'pid:$editor_pid' }))")
if ! rg -q -x 'ok' <<<"$dispatch_result"; then
  printf 'error: Hyprland rejected the compositor-routed key: %s\n' \
    "$dispatch_result" >&2
  exit 1
fi

wait_for_marker 'op=line-window-compositor-key-received' >/dev/null
presented_line=$(wait_for_marker \
  'op=line-window-presented step=next-window ' "$PRESENTATION_TIMEOUT_SECONDS")
if ! grep -Fq 'input=compositor-routed-key' <<<"$presented_line"; then
  printf 'error: next-window presentation did not use the compositor key input\n' >&2
  exit 1
fi

compositor_record=$(python3 - "$editor_log" "$key" <<'PY'
import re
import sys

text = open(sys.argv[1], encoding="utf-8", errors="replace").read()
expected_key = sys.argv[2]
expected_keysym = {"left": "ff51", "right": "ff53"}[expected_key]
key_events = re.findall(
    r"plainroot-toolkit-input event=key-down steady_ns=(\d+) "
    r"target=(\d+) keycode=(\d+) keysym=0x([0-9a-fA-F]+)", text
)
handled = re.search(
    r"op=line-window-compositor-key-received key=(\d+) "
    r"action_started_ns=(\d+) baseline_frame_sequence=(\d+)", text
)
presented = re.search(
    r"op=line-window-presented step=next-window "
    r"latency_ms=([0-9.]+) presented_monotonic_ns=(\d+) "
    r"frame_sequence=(\d+).* input=compositor-routed-key",
    text,
)
if handled is None or presented is None:
    raise SystemExit("missing toolkit key, editor callback, or presented-frame record")
callback_ns = int(handled.group(2))
presented_ns = int(presented.group(2))
matching_keys = [
    event for event in key_events
    if event[3].lower() == expected_keysym and int(event[0]) <= callback_ns
]
if not matching_keys:
    raise SystemExit(
        f"missing compositor-routed {expected_key} key event before the editor callback"
    )
key_ns, target, keycode, keysym = max(matching_keys, key=lambda event: int(event[0]))
key_ns, target, keycode = int(key_ns), int(target), int(keycode)
keysym = int(keysym, 16)
if not key_ns <= callback_ns <= presented_ns:
    raise SystemExit(
        "monotonic timestamps are out of order: "
        f"toolkit={key_ns} callback={callback_ns} presented={presented_ns}"
    )
print(
    "plainroot-editor-large-profile "
    "op=compositor-key-to-presented-frame success=1 "
    f"direction={expected_key} target={target} keycode={keycode} keysym=0x{keysym:x} "
    f"toolkit_event_ns={key_ns} editor_callback_ns={callback_ns} "
    f"presented_ns={presented_ns} "
    f"event_to_present_ms={(presented_ns - key_ns) / 1_000_000:.3f} "
    f"toolkit_dispatch_ms={(callback_ns - key_ns) / 1_000_000:.3f} "
    f"frame_sequence={presented.group(3)}"
)
PY
)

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
printf '%s\n' "$compositor_record"
