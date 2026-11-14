#!/usr/bin/env bash
set -Eeuo pipefail

editor_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
workspace_root="$(cd -- "$editor_root/.." && pwd -P)"
source "$editor_root/scripts/profile-runtime-env.sh"

if (($# < 2 || $# > 3)); then
  printf 'Usage: %s copy|cut|cancel FIXTURE [PROFILE_DIR]\n' "${0##*/}" >&2
  exit 2
fi
mode="$1"
fixture="$2"
profile_dir="${3:-$workspace_root/build/large-document-measurements/clipboard-$mode-$(date -u +%Y%m%dT%H%M%SZ)}"
if [[ "$mode" != copy && "$mode" != cut && "$mode" != cancel ]]; then
  printf 'error: mode must be copy, cut, or cancel\n' >&2
  exit 2
fi
if [[ "$fixture" != /* ]]; then
  fixture="$workspace_root/$fixture"
fi
if [[ "$profile_dir" != /* ]]; then
  profile_dir="$workspace_root/$profile_dir"
fi
if [[ ! -r "$fixture" || ! -f "$fixture" ]]; then
  printf 'error: readable fixture required: %s\n' "$fixture" >&2
  exit 2
fi

if [[ -z "${HYPRLAND_INSTANCE_SIGNATURE:-}" ||
      -z "${PLAINROOT_DEBUG_SESSION_LOG:-}" ||
      -z "${XDG_RUNTIME_DIR:-}" ||
      "${XDG_RUNTIME_DIR##*/}" != d.* ]] ||
    ! command -v hyprctl >/dev/null 2>&1 ||
    [[ ! -S "${XDG_RUNTIME_DIR:-}/hypr/${HYPRLAND_INSTANCE_SIGNATURE:-}/.socket.sock" ]]; then
  printf 'error: run this profile inside its isolated just debug-session\n' >&2
  exit 2
fi
for command_name in wl-copy wl-paste python3 sha256sum cmp timeout; do
  if ! command -v "$command_name" >/dev/null 2>&1; then
    printf 'error: required command is missing: %s\n' "$command_name" >&2
    exit 2
  fi
done

editor="${PLAINROOT_EDITOR_BINARY:-${PLAINROOT_EDITOR_BIN:-$workspace_root/build/plainroot-editor/plainroot-editor}}"
if [[ "$editor" != /* ]]; then
  editor="$workspace_root/$editor"
fi
if [[ ! -x "$editor" ]]; then
  printf 'error: editor binary is not executable: %s\n' "$editor" >&2
  exit 2
fi

if [[ -e "$profile_dir" ]]; then
  if [[ ! -d "$profile_dir" ]] ||
      [[ -n "$(find "$profile_dir" -mindepth 1 -maxdepth 1 -print -quit)" ]]; then
    printf 'error: profile directory must be new or empty: %s\n' "$profile_dir" >&2
    exit 2
  fi
else
  mkdir -p -- "$profile_dir"
fi
working_file="$profile_dir/$mode-document.txt"
clipboard_file="$profile_dir/clipboard.txt"
clipboard_temp="$profile_dir/clipboard.pending"
sentinel_file="$profile_dir/clipboard-sentinel.txt"
editor_log="$profile_dir/editor.log"
memory_samples="$profile_dir/editor-process-memory.tsv"
memory_sampler="$editor_root/scripts/sample-large-document-process-memory.py"
if [[ -e "$working_file" || -e "$clipboard_file" || -e "$editor_log" ]]; then
  printf 'error: refusing to overwrite files in existing profile directory: %s\n' \
    "$profile_dir" >&2
  exit 2
fi

plainroot_editor_prepare_profile_runtime "$editor" "$workspace_root" "$profile_dir"
cp --reflink=auto -- "$fixture" "$working_file"
if ! cmp --silent -- "$fixture" "$working_file"; then
  printf 'error: profile input copy differs from fixture\n' >&2
  exit 1
fi
expected_bytes="$(stat -c '%s' -- "$fixture")"
expected_sha256="$(sha256sum -- "$fixture" | awk '{print $1}')"
sentinel="plainroot-clipboard-profile-${BASHPID}-${RANDOM}"
printf '%s' "$sentinel" >"$sentinel_file"
editor_pid=""
sampler_pid=""
wl_paste_pid=""

cleanup() {
  local status=$?
  trap - EXIT INT TERM
  if [[ -n "$wl_paste_pid" ]]; then
    kill -TERM "$wl_paste_pid" 2>/dev/null || true
    wait "$wl_paste_pid" 2>/dev/null || true
  fi
  if [[ -n "$editor_pid" ]]; then
    kill -TERM "$editor_pid" 2>/dev/null || true
    wait "$editor_pid" 2>/dev/null || true
  fi
  if [[ -n "$sampler_pid" ]]; then
    wait "$sampler_pid" 2>/dev/null || true
  fi
  hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" \
    eval "hl.dispatch(hl.dsp.exit())" >/dev/null 2>&1 || true
  exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

editor_environment=(
  PLAINROOT_EDITOR_LARGE_DOCUMENTS=1
  PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1
)
if [[ "$mode" == cancel ]]; then
  mkdir -p -- "$profile_dir/cache"
  editor_environment+=("XDG_CACHE_HOME=$profile_dir/cache")
fi
env "${editor_environment[@]}" "$editor" "$working_file" \
  >"$editor_log" 2>&1 &
editor_pid=$!
python3 "$memory_sampler" "$editor_pid" "$memory_samples" \
  --interval-ms "${PLAINROOT_CLIPBOARD_MEMORY_INTERVAL_MS:-25}" &
sampler_pid=$!

indexed=0
for ((attempt = 0; attempt < 1800; ++attempt)); do
  if rg -q 'op=open-to-index-complete.*success=1' "$editor_log"; then
    indexed=1
    break
  fi
  if ! kill -0 "$editor_pid" 2>/dev/null; then
    cat -- "$editor_log" >&2
    printf 'error: editor exited before indexing completed\n' >&2
    exit 1
  fi
  sleep 0.1
done
if ((indexed == 0)); then
  cat -- "$editor_log" >&2
  printf 'error: timed out waiting for document indexing\n' >&2
  exit 1
fi

window_address="$(hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" -j clients |
  python3 -c '
import json, sys
pid = int(sys.argv[1])
for client in json.load(sys.stdin):
    if int(client.get("pid", -1)) == pid:
        print(client.get("address", ""))
        break
' "$editor_pid")"
if [[ -z "$window_address" ]]; then
  hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" -j clients >"$profile_dir/clients.json"
  cat -- "$profile_dir/clients.json" >&2
  printf 'error: could not locate the editor window in the nested compositor\n' >&2
  exit 1
fi

if [[ "$mode" == cancel ]]; then
  printf '%s' "$sentinel" | wl-copy --type text/plain
  if ! timeout 5s wl-paste --no-newline >"$clipboard_temp" 2>/dev/null ||
      ! cmp --silent -- "$sentinel_file" "$clipboard_temp"; then
    printf 'error: could not establish the clipboard sentinel\n' >&2
    exit 1
  fi
else
  printf '%s' "$sentinel" | wl-copy --type application/x-plainroot-profile-sentinel
  if ! timeout 5s wl-paste --type application/x-plainroot-profile-sentinel \
        --no-newline >"$clipboard_temp" ||
      ! cmp --silent -- "$sentinel_file" "$clipboard_temp"; then
    printf 'error: could not establish the clipboard sentinel\n' >&2
    exit 1
  fi
fi
rm -f -- "$clipboard_temp"

hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" dispatch \
  "hl.dsp.focus({ window = 'address:$window_address' })" >/dev/null
sleep 0.2
hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" dispatch \
  "hl.dsp.send_shortcut({ mods = 'CTRL', key = 'A', window = 'address:$window_address' })" \
  >/dev/null
sleep 0.1
request_ns="$(date +%s%N)"
if [[ "$mode" == cut ]]; then key=X; else key=C; fi
hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" dispatch \
  "hl.dsp.send_shortcut({ mods = 'CTRL', key = '$key', window = 'address:$window_address' })" \
  >/dev/null

reader_completed=0
document_became_empty_ns=0
if [[ "$mode" == cancel ]]; then
  probe_bytes=64
  expected_prefix="$profile_dir/fixture-prefix.txt"
  first_abort_prefix="$profile_dir/first-abort-prefix.txt"
  second_abort_prefix="$profile_dir/second-abort-prefix.txt"
  prefix_reader_stderr="$profile_dir/prefix-reader.stderr"
  competing_owner_file="$profile_dir/competing-owner.txt"
  competing_owner="plainroot-clipboard-competing-owner-${BASHPID}-${RANDOM}"
  head -c "$probe_bytes" -- "$fixture" >"$expected_prefix"

  read_clipboard_prefix() {
    local destination=$1
    rm -f -- "$clipboard_temp"
    set +e
    timeout --signal=TERM --kill-after=2s 5s \
      wl-paste --no-newline 2>>"$prefix_reader_stderr" |
      head -c "$probe_bytes" >"$clipboard_temp"
    local -a pipeline_status=("${PIPESTATUS[@]}")
    set -e
    last_prefix_reader_status="${pipeline_status[0]:-unknown}"
    last_prefix_consumer_status="${pipeline_status[1]:-unknown}"
    mv -- "$clipboard_temp" "$destination"
  }

  wait_for_document_prefix() {
    local destination=$1
    for ((attempt = 0; attempt < 600; ++attempt)); do
      read_clipboard_prefix "$destination"
      if cmp --silent -- "$expected_prefix" "$destination"; then
        return 0
      fi
      if ! kill -0 "$editor_pid" 2>/dev/null; then
        cat -- "$editor_log" >&2
        printf 'error: editor exited while waiting for clipboard data\n' >&2
        return 1
      fi
      sleep 0.05
    done
    return 1
  }

  if ! wait_for_document_prefix "$first_abort_prefix"; then
    cat -- "$editor_log" >&2
    printf 'error: did not receive the document prefix for the abort probe\n' >&2
    exit 1
  fi
  first_abort_reader_status="$last_prefix_reader_status"

  printf '%s' "$competing_owner" | wl-copy --type text/plain
  printf '%s' "$competing_owner" >"$sentinel_file"
  if ! timeout 5s wl-paste --no-newline >"$competing_owner_file" 2>/dev/null ||
      ! cmp --silent -- "$sentinel_file" "$competing_owner_file"; then
    printf 'error: the competing clipboard owner did not become active\n' >&2
    exit 1
  fi
  if ! kill -0 "$editor_pid" 2>/dev/null ||
      ! cmp --silent -- "$fixture" "$working_file"; then
    printf 'error: aborted clipboard read changed or terminated the editor\n' >&2
    exit 1
  fi

  clipboard_spool_fd_count() {
    local count=0 descriptor target
    for descriptor in "/proc/$editor_pid"/fd/*; do
      [[ -e "$descriptor" ]] || continue
      target="$(readlink -- "$descriptor" 2>/dev/null || true)"
      if [[ "$target" == *"$profile_dir/cache/plainroot/editor/clipboard/selection-"* ]]; then
        count=$((count + 1))
      fi
    done
    printf '%s' "$count"
  }

  clipboard_spool_fds_after_replace="$(clipboard_spool_fd_count)"
  for ((attempt = 0; attempt < 100; ++attempt)); do
    ((clipboard_spool_fds_after_replace == 0)) && break
    sleep 0.05
    clipboard_spool_fds_after_replace="$(clipboard_spool_fd_count)"
  done
  if ((clipboard_spool_fds_after_replace != 0)); then
    printf 'error: clipboard spool descriptors remain after owner replacement (%s)\n' \
      "$clipboard_spool_fds_after_replace" >&2
    exit 1
  fi

  hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" dispatch \
    "hl.dsp.focus({ window = 'address:$window_address' })" >/dev/null
  hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" dispatch \
    "hl.dsp.send_shortcut({ mods = 'CTRL', key = 'A', window = 'address:$window_address' })" \
    >/dev/null
  sleep 0.1
  request_ns="$(date +%s%N)"
  hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" dispatch \
    "hl.dsp.send_shortcut({ mods = 'CTRL', key = 'C', window = 'address:$window_address' })" \
    >/dev/null
  if ! wait_for_document_prefix "$second_abort_prefix"; then
    cat -- "$editor_log" >&2
    printf 'error: Copy did not recover after clipboard cancellation and replacement\n' >&2
    exit 1
  fi
  second_abort_reader_status="$last_prefix_reader_status"

  rm -f -- "$clipboard_temp"
  timeout --signal=TERM --kill-after=2s 300s \
    wl-paste --no-newline >"$clipboard_temp" 2>/dev/null &
  wl_paste_pid=$!
  if wait "$wl_paste_pid"; then
    wl_paste_pid=""
    mv -- "$clipboard_temp" "$clipboard_file"
    reader_completed=1
  else
    wl_paste_pid=""
    rm -f -- "$clipboard_temp"
  fi
else
  for ((attempt = 0; attempt < 600; ++attempt)); do
    rm -f -- "$clipboard_temp"
    timeout --signal=TERM --kill-after=2s 300s \
      wl-paste --no-newline >"$clipboard_temp" 2>/dev/null &
    wl_paste_pid=$!
    while kill -0 "$wl_paste_pid" 2>/dev/null; do
      if [[ "$mode" == cut && "$document_became_empty_ns" == 0 ]] &&
          rg -q 'op=viewport-content bytes=0' "$editor_log"; then
        document_became_empty_ns="$(date +%s%N)"
      fi
      sleep 0.05
    done
    if wait "$wl_paste_pid"; then
      wl_paste_pid=""
      if cmp --silent -- "$sentinel_file" "$clipboard_temp"; then
        rm -f -- "$clipboard_temp"
        sleep 0.1
        continue
      fi
      mv -- "$clipboard_temp" "$clipboard_file"
      reader_completed=1
      break
    fi
    wl_paste_pid=""
    rm -f -- "$clipboard_temp"
    sleep 0.1
  done
fi
if ((reader_completed == 0)); then
  cat -- "$editor_log" >&2
  printf 'error: external reader did not receive the full document clipboard\n' >&2
  exit 1
fi

actual_bytes="$(stat -c '%s' -- "$clipboard_file")"
actual_sha256="$(sha256sum -- "$clipboard_file" | awk '{print $1}')"
if [[ "$actual_bytes" != "$expected_bytes" ]] ||
    ! cmp --silent -- "$fixture" "$clipboard_file" ||
    [[ "$actual_sha256" != "$expected_sha256" ]]; then
  printf 'error: external clipboard content does not exactly match the fixture\n' >&2
  exit 1
fi

if [[ "$mode" == copy || "$mode" == cancel ]]; then
  if ! cmp --silent -- "$fixture" "$working_file"; then
    printf 'error: copy changed the source document\n' >&2
    exit 1
  fi
else
  if [[ "$document_became_empty_ns" == 0 ]]; then
    for ((attempt = 0; attempt < 300; ++attempt)); do
      if rg -q 'op=viewport-content bytes=0' "$editor_log"; then
        document_became_empty_ns="$(date +%s%N)"
        break
      fi
      sleep 0.05
    done
  fi
  if [[ "$document_became_empty_ns" == 0 ]]; then
    cat -- "$editor_log" >&2
    printf 'error: Cut did not clear the editor viewport after offering clipboard data\n' >&2
    exit 1
  fi
  hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" dispatch \
    "hl.dsp.send_shortcut({ mods = 'CTRL', key = 'S', window = 'address:$window_address' })" \
    >/dev/null
  saved_empty=0
  for ((attempt = 0; attempt < 600; ++attempt)); do
    if rg -q 'op=save-result.*committed=1.*dirty=0' "$editor_log" &&
        [[ "$(stat -c '%s' -- "$working_file")" == 0 ]]; then
      saved_empty=1
      break
    fi
    if ! kill -0 "$editor_pid" 2>/dev/null; then
      break
    fi
    sleep 0.1
  done
  if ((saved_empty == 0)); then
    cat -- "$editor_log" >&2
    printf 'error: cut did not save an empty document after clipboard ownership\n' >&2
    exit 1
  fi
fi

read_finished_ns="$(date +%s%N)"
{
  printf 'mode=%s\nresult=exact-match\n' "$mode"
  printf 'source_bytes=%s\nclipboard_bytes=%s\n' "$expected_bytes" "$actual_bytes"
  printf 'source_sha256=%s\nclipboard_sha256=%s\n' "$expected_sha256" "$actual_sha256"
  printf 'external_reader_ms=%s\n' "$(((read_finished_ns - request_ns) / 1000000))"
  if [[ "$mode" == cancel ]]; then
    printf 'aborted_prefix_bytes=%s\n' \
      "$(stat -c '%s' -- "$first_abort_prefix")"
    printf 'first_abort_reader_status=%s\n' "$first_abort_reader_status"
    printf 'second_abort_reader_status=%s\n' "$second_abort_reader_status"
    printf 'competing_owner_verified=1\n'
    printf 'clipboard_spool_fds_after_replace=%s\n' \
      "$clipboard_spool_fds_after_replace"
    printf 'copy_recovered_after_replace=1\n'
  fi
  if [[ "$mode" == cut ]]; then
    printf 'cut_request_to_empty_view_ms=%s\n' \
      "$(((document_became_empty_ns - request_ns) / 1000000))"
    printf 'post_cut_saved_document_bytes=%s\n' \
      "$(stat -c '%s' -- "$working_file")"
  fi
  printf 'editor=%s\n' "$editor"
  printf 'runtime_libraries=%s/runtime-libraries.txt\n' "$profile_dir"
} >"$profile_dir/summary.txt"
cat -- "$profile_dir/summary.txt"

kill -TERM "$editor_pid"
wait "$editor_pid" || true
editor_pid=""
wait "$sampler_pid"
sampler_pid=""
cat -- "$profile_dir/editor-process-memory.summary.tsv"
