#!/usr/bin/env bash
set -Eeuo pipefail

editor_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
workspace_root="$(cd -- "$editor_root/.." && pwd -P)"
source "$workspace_root/scripts/workspace-paths.sh"
build_root="$(workspace_build_root "$workspace_root")"
source "$editor_root/scripts/profile-runtime-env.sh"

if (($# < 1 || $# > 4)); then
  printf 'Usage: %s FIXTURE [PASTE_BYTES [PROFILE_DIR [MODE]]]\n' \
    "${0##*/}" >&2
  exit 2
fi
fixture="$1"
paste_bytes="${2:-4096}"
profile_dir="${3:-$build_root/large-document-measurements/clipboard-paste-$(date -u +%Y%m%dT%H%M%SZ)}"
paste_mode="${4:-replace-all}"
maximum_paste_bytes=$((1024 * 1024))
if [[ ! "$paste_bytes" =~ ^[1-9][0-9]*$ ]] ||
    ((${#paste_bytes} > ${#maximum_paste_bytes})) ||
    ((10#$paste_bytes > maximum_paste_bytes)); then
  printf 'error: paste payload must be between 1 byte and 1 MiB (%u bytes)\n' \
    "$maximum_paste_bytes" >&2
  exit 2
fi
if [[ "$paste_mode" != replace-all && "$paste_mode" != append-eof ]]; then
  printf 'error: paste mode must be replace-all or append-eof\n' >&2
  exit 2
fi
if [[ "$fixture" != /* ]]; then fixture="$workspace_root/$fixture"; fi
if [[ "$profile_dir" != /* ]]; then profile_dir="$workspace_root/$profile_dir"; fi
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

editor="${PLAINROOT_EDITOR_BINARY:-${PLAINROOT_EDITOR_BIN:-$build_root/plainroot-editor/plainroot-editor}}"
if [[ "$editor" != /* ]]; then editor="$workspace_root/$editor"; fi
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

working_file="$profile_dir/working-document.txt"
payload_file="$profile_dir/paste-payload.txt"
clipboard_readback="$profile_dir/clipboard-readback.txt"
editor_log="$profile_dir/editor.log"
memory_samples="$profile_dir/editor-process-memory.tsv"
memory_sampler="$editor_root/scripts/sample-large-document-process-memory.py"
fixture_bytes="$(stat -c '%s' -- "$fixture")"
fixture_sha256="$(sha256sum -- "$fixture" | awk '{print $1}')"
cp --reflink=auto -- "$fixture" "$working_file"
if ! cmp --silent -- "$fixture" "$working_file"; then
  printf 'error: working copy differs from the input fixture\n' >&2
  exit 1
fi
python3 - "$payload_file" "$paste_bytes" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
length = int(sys.argv[2])
seed = b"Plainroot clipboard paste profile | "
payload = (seed * ((length + len(seed) - 1) // len(seed)))[:length]
path.write_bytes(payload)
PY
payload_sha256="$(sha256sum -- "$payload_file" | awk '{print $1}')"
plainroot_editor_prepare_profile_runtime "$editor" "$workspace_root" "$profile_dir"

editor_pid=""
sampler_pid=""
cleanup() {
  local status=$?
  trap - EXIT INT TERM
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

if ! wl-copy --type text/plain <"$payload_file"; then
  printf 'error: wl-copy could not publish the test payload\n' >&2
  exit 1
fi
if ! timeout 10s wl-paste --no-newline >"$clipboard_readback" 2>/dev/null ||
    ! cmp --silent -- "$payload_file" "$clipboard_readback"; then
  printf 'error: wl-paste did not read back the exact test payload\n' >&2
  exit 1
fi

mkdir -p -- "$profile_dir/state"
env \
  PLAINROOT_EDITOR_LARGE_DOCUMENTS=1 \
  PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1 \
  PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_MEMORY_BASELINE=1 \
  PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN=1 \
  PLAINROOT_PROFILE_INPUT=1 \
  "XDG_STATE_HOME=$profile_dir/state" \
  "$editor" "$working_file" >"$editor_log" 2>&1 &
editor_pid=$!
python3 "$memory_sampler" "$editor_pid" "$memory_samples" \
  --interval-ms "${PLAINROOT_CLIPBOARD_PASTE_MEMORY_INTERVAL_MS:-5}" &
sampler_pid=$!

wait_for_log() {
  local pattern="$1" attempts="$2"
  for ((attempt = 0; attempt < attempts; ++attempt)); do
    if rg -q -- "$pattern" "$editor_log"; then return 0; fi
    if ! kill -0 "$editor_pid" 2>/dev/null; then
      cat -- "$editor_log" >&2
      printf 'error: editor exited while waiting for profile marker: %s\n' "$pattern" >&2
      return 1
    fi
    sleep 0.1
  done
  cat -- "$editor_log" >&2
  printf 'error: timed out waiting for profile marker: %s\n' "$pattern" >&2
  return 1
}

if ! wait_for_log 'op=open-to-index-complete.*success=1' 1800; then exit 1; fi
index_line="$(rg 'op=open-to-index-complete .*success=1' "$editor_log" | tail -n 1)"
document_line_count="$(sed -n 's/.* line=\([0-9][0-9]*\) source_bytes=.*/\1/p' <<<"$index_line")"
if [[ ! "$document_line_count" =~ ^[1-9][0-9]*$ ]]; then
  cat -- "$editor_log" >&2
  printf 'error: completed index did not report the document line count\n' >&2
  exit 1
fi
if [[ "$paste_mode" == append-eof ]]; then
  expected_document_bytes=$((fixture_bytes + paste_bytes))
  expected_first_line=$((document_line_count > 16 ? document_line_count - 15 : 1))
  seek_single_line_end=0
  if ((document_line_count == 1 && fixture_bytes > 6144)); then
    seek_single_line_end=1
  fi
else
  expected_document_bytes=$paste_bytes
  expected_first_line=1
  seek_single_line_end=0
fi
window_address="$(hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" -j clients |
  python3 -c '
import json, sys
pid = int(sys.argv[1])
matches = [entry for entry in json.load(sys.stdin)
           if int(entry.get("pid", -1)) == pid]
if len(matches) == 1:
    print(matches[0].get("address", ""))
' "$editor_pid")"
if [[ -z "$window_address" ]]; then
  hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" -j clients >"$profile_dir/clients.json"
  cat -- "$profile_dir/clients.json" >&2
  printf 'error: could not locate the editor window in the isolated compositor\n' >&2
  exit 1
fi
hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" dispatch \
  "hl.dsp.focus({ window = 'address:$window_address' })" >/dev/null
sleep 0.15
send_shortcut() {
  local modifiers="$1" key="$2"
  hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" dispatch \
    "hl.dsp.send_shortcut({ mods = '$modifiers', key = '$key', window = 'address:$window_address' })" \
    >/dev/null
}
if [[ "$paste_mode" == append-eof ]]; then
  send_shortcut CTRL G
  sleep 0.1
  send_shortcut SHIFT TAB
  sleep 0.05
  remaining_line="$document_line_count"
  while [[ -n "$remaining_line" ]]; do
    digit="${remaining_line:0:1}"
    remaining_line="${remaining_line:1}"
    send_shortcut '' "$digit"
    sleep 0.02
  done
  send_shortcut '' TAB
  send_shortcut '' RETURN
  if ! wait_for_log "op=viewport-content .*first_line=$expected_first_line " 600; then
    exit 1
  fi
  if ((seek_single_line_end)); then
    paste_marker_count_before_seek="$(rg -c 'op=viewport-content ' "$editor_log" || true)"
    if [[ -z "$paste_marker_count_before_seek" ]]; then paste_marker_count_before_seek=0; fi
    send_shortcut '' RIGHT
    if ! wait_for_log 'op=line-window-read line=1 requested_offset=0 .*result=0' 600; then
      exit 1
    fi
    first_window_ready=0
    for ((attempt = 0; attempt < 600; ++attempt)); do
      paste_marker_count_after_first_window="$(rg -c 'op=viewport-content ' "$editor_log" || true)"
      if [[ -z "$paste_marker_count_after_first_window" ]]; then paste_marker_count_after_first_window=0; fi
      if ((paste_marker_count_after_first_window > paste_marker_count_before_seek)); then
        first_window_ready=1
        break
      fi
      if ! kill -0 "$editor_pid" 2>/dev/null; then
        cat -- "$editor_log" >&2
        printf 'error: editor exited before the first long-line window was synchronized\n' >&2
        exit 1
      fi
      sleep 0.05
    done
    if ((first_window_ready == 0)); then
      cat -- "$editor_log" >&2
      printf 'error: the first long-line window was not synchronized\n' >&2
      exit 1
    fi
    paste_marker_count_before_end="$(rg -c 'op=viewport-content ' "$editor_log" || true)"
    if [[ -z "$paste_marker_count_before_end" ]]; then paste_marker_count_before_end=0; fi
    send_shortcut CTRL END
    expected_seek_offset=$((fixture_bytes - 1))
    seek_complete=0
    for ((attempt = 0; attempt < 1200; ++attempt)); do
      end_window_line="$(rg 'op=line-window-read line=1 requested_offset=[1-9][0-9]* .*result=0' "$editor_log" | tail -n 1 || true)"
      if [[ -n "$end_window_line" ]]; then
        IFS=' ' read -r actual_offset window_bytes < <(
          sed -n 's/.*actual_offset=\([0-9][0-9]*\) bytes=\([0-9][0-9]*\) indexed=.*/\1 \2/p' \
            <<<"$end_window_line")
        paste_marker_count_after_seek="$(rg -c 'op=viewport-content ' "$editor_log" || true)"
        if [[ -z "$paste_marker_count_after_seek" ]]; then paste_marker_count_after_seek=0; fi
        if [[ "$actual_offset" =~ ^[0-9]+$ && "$window_bytes" =~ ^[0-9]+$ ]] &&
            ((actual_offset + window_bytes >= expected_seek_offset)) &&
            ((paste_marker_count_after_seek > paste_marker_count_before_end)); then
          seek_complete=1
          break
        fi
      fi
      if ! kill -0 "$editor_pid" 2>/dev/null; then
        cat -- "$editor_log" >&2
        printf 'error: editor exited while seeking to the end of the long line\n' >&2
        exit 1
      fi
      sleep 0.05
    done
    if ((seek_complete == 0)); then
      cat -- "$editor_log" >&2
      printf 'error: the editor did not seek to the end of the single long line\n' >&2
      exit 1
    fi
  fi
  if ((!seek_single_line_end)); then
    send_shortcut CTRL END
    sleep 0.05
  fi
else
  send_shortcut CTRL A
  sleep 0.1
fi
paste_input_count_before="$(rg -c 'plainroot-toolkit-input event=key-down .*keysym=0x76 ' "$editor_log" || true)"
if [[ -z "$paste_input_count_before" ]]; then paste_input_count_before=0; fi
paste_marker_count_before="$(rg -c 'op=viewport-content ' "$editor_log" || true)"
if [[ -z "$paste_marker_count_before" ]]; then paste_marker_count_before=0; fi
send_shortcut CTRL V

paste_complete=0
for ((attempt = 0; attempt < 1800; ++attempt)); do
  paste_marker_count_after="$(rg -c 'op=viewport-content ' "$editor_log" || true)"
  if [[ -z "$paste_marker_count_after" ]]; then paste_marker_count_after=0; fi
  if rg -q "op=edit-stages .*source_bytes=${expected_document_bytes}([[:space:]]|$)" "$editor_log" &&
      ((paste_marker_count_after > paste_marker_count_before)); then
    paste_complete=1
    break
  fi
  if ! kill -0 "$editor_pid" 2>/dev/null; then
    cat -- "$editor_log" >&2
    printf 'error: editor exited before the pasted viewport was synchronized\n' >&2
    exit 1
  fi
  sleep 0.01
done
if ((paste_complete == 0)); then
  cat -- "$editor_log" >&2
  printf 'error: paste did not produce the expected indexed-document edit\n' >&2
  exit 1
fi

paste_input_line="$(rg 'plainroot-toolkit-input event=key-down .*keysym=0x76 ' "$editor_log" | tail -n 1)"
paste_viewport_line="$(rg 'op=viewport-content ' "$editor_log" | tail -n 1)"
paste_input_ns="$(sed -n 's/.*steady_ns=\([0-9][0-9]*\).*/\1/p' <<<"$paste_input_line")"
paste_viewport_ns="$(sed -n 's/.*monotonic_ns=\([0-9][0-9]*\).*/\1/p' <<<"$paste_viewport_line")"
paste_input_count_after="$(rg -c 'plainroot-toolkit-input event=key-down .*keysym=0x76 ' "$editor_log" || true)"
if [[ -z "$paste_input_ns" || -z "$paste_viewport_ns" ||
      -z "$paste_input_count_after" ]] ||
    ((paste_input_count_after <= paste_input_count_before)) ||
    ((paste_viewport_ns < paste_input_ns)); then
  cat -- "$editor_log" >&2
  printf 'error: missing compositor key or viewport synchronization timestamps\n' >&2
  exit 1
fi
paste_to_viewport_ms="$(awk -v start="$paste_input_ns" -v finish="$paste_viewport_ns" \
  'BEGIN { printf "%.3f", (finish - start) / 1000000 }')"

send_shortcut CTRL S
if ! wait_for_log 'op=save-result .*committed=1 .*dirty=0 ' 600; then exit 1; fi
if [[ "$(stat -c '%s' -- "$working_file")" != "$expected_document_bytes" ]]; then
  printf 'error: saved document has an unexpected size\n' >&2
  exit 1
fi
if [[ "$paste_mode" == append-eof ]]; then
  saved_tail="$profile_dir/saved-document-tail.txt"
  if ! cmp --silent --bytes="$fixture_bytes" -- "$fixture" "$working_file" ||
      ! tail -c "$paste_bytes" -- "$working_file" >"$saved_tail" ||
      ! cmp --silent -- "$payload_file" "$saved_tail"; then
    printf 'error: saved document does not equal the fixture plus the clipboard payload\n' >&2
    exit 1
  fi
else
  if ! cmp --silent -- "$payload_file" "$working_file" ||
      [[ "$(sha256sum -- "$working_file" | awk '{print $1}')" != "$payload_sha256" ]]; then
    printf 'error: saved document does not exactly match the clipboard payload\n' >&2
    exit 1
  fi
fi
if [[ "$(stat -c '%s' -- "$fixture")" != "$fixture_bytes" ]] ||
    [[ "$(sha256sum -- "$fixture" | awk '{print $1}')" != "$fixture_sha256" ]]; then
  printf 'error: the input fixture changed during the clipboard paste profile\n' >&2
  exit 1
fi

baseline_line="$(rg 'op=process-memory stage=empty-editor-baseline ' "$editor_log" || true)"
baseline_private_kib="$(sed -n 's/.*private_kib=\([0-9][0-9]*\).*/\1/p' <<<"$baseline_line")"
if [[ -z "$baseline_private_kib" ]]; then
  cat -- "$editor_log" >&2
  printf 'error: empty-editor private-memory baseline is missing\n' >&2
  exit 1
fi
kill -TERM "$editor_pid"
wait "$editor_pid" || true
editor_pid=""
wait "$sampler_pid"
sampler_pid=""
IFS=$'\t' read -r sample_count sampled_private_peak_kib < <(
  awk -F '\t' 'NR == 1 { next } { count++; if ($5 > peak) peak = $5 }
    END { if (count == 0) exit 1; printf "%d\t%d\n", count, peak }' \
    "$memory_samples"
) || {
  printf 'error: process-memory sampler collected no samples\n' >&2
  exit 1
}
additional_private_peak_kib=$((sampled_private_peak_kib - baseline_private_kib))
if ((additional_private_peak_kib < 0)); then additional_private_peak_kib=0; fi
{
  printf 'result=exact-clipboard-paste\n'
  printf 'workload=%s-256m-document-and-paste\n' "$paste_mode"
  printf 'paste_mode=%s\n' "$paste_mode"
  printf 'source_bytes=%s\nsource_sha256=%s\n' "$fixture_bytes" "$fixture_sha256"
  printf 'payload_bytes=%s\npayload_sha256=%s\n' "$paste_bytes" "$payload_sha256"
  printf 'saved_document_bytes=%s\nsaved_document_matches_expected=1\n' \
    "$(stat -c '%s' -- "$working_file")"
  printf 'paste_input_to_viewport_sync_ms=%s\n' "$paste_to_viewport_ms"
  printf 'paste_input_monotonic_ns=%s\nviewport_sync_monotonic_ns=%s\n' \
    "$paste_input_ns" "$paste_viewport_ns"
  printf 'empty_editor_private_baseline_kib=%s\n' "$baseline_private_kib"
  printf 'sampled_private_peak_kib=%s\nadditional_sampled_private_peak_kib=%s\n' \
    "$sampled_private_peak_kib" "$additional_private_peak_kib"
  printf 'memory_sample_count=%s\n' "$sample_count"
  printf 'memory_sample_interval_ms=%s\n' "${PLAINROOT_CLIPBOARD_PASTE_MEMORY_INTERVAL_MS:-5}"
  printf 'clipboard_readback_matches_payload=1\n'
  printf 'editor=%s\nruntime_libraries=%s/runtime-libraries.txt\n' \
    "$editor" "$profile_dir"
} >"$profile_dir/summary.txt"
cat -- "$profile_dir/summary.txt"
