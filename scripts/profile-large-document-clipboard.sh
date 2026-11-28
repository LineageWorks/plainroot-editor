#!/usr/bin/env bash
set -Eeuo pipefail

editor_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
workspace_root="$(cd -- "$editor_root/.." && pwd -P)"
source "$workspace_root/scripts/workspace-paths.sh"
build_root="$(workspace_build_root "$workspace_root")"
source "$editor_root/scripts/profile-runtime-env.sh"

if (($# < 2 || $# > 3)); then
  printf 'Usage: %s copy|cut|cancel|cut-failure FIXTURE [PROFILE_DIR]\n' "${0##*/}" >&2
  exit 2
fi
mode="$1"
fixture="$2"
profile_dir="${3:-$build_root/large-document-measurements/clipboard-$mode-$(date -u +%Y%m%dT%H%M%SZ)}"
baseline_settle_ms="${PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN_MS:-500}"
if [[ "$mode" != copy && "$mode" != cut && "$mode" != cancel &&
      "$mode" != cut-failure ]]; then
  printf 'error: mode must be copy, cut, cancel, or cut-failure\n' >&2
  exit 2
fi
if [[ ! "$baseline_settle_ms" =~ ^[1-9][0-9]*$ ]] ||
    ((10#$baseline_settle_ms > 5000)); then
  printf 'error: PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN_MS must be 1..5000\n' >&2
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
if [[ "$mode" == cut-failure ]] && ! command -v cc >/dev/null 2>&1; then
  printf 'error: C compiler is required for the cut-failure profile shim\n' >&2
  exit 2
fi

editor="${PLAINROOT_EDITOR_BINARY:-${PLAINROOT_EDITOR_BIN:-$build_root/plainroot-editor/plainroot-editor}}"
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
memory_summary="$profile_dir/editor-process-memory.summary.tsv"
memory_comparison="$profile_dir/memory-comparison.tsv"
memory_sampler="$editor_root/scripts/sample-large-document-process-memory.py"
if [[ -e "$working_file" || -e "$clipboard_file" || -e "$editor_log" ]]; then
  printf 'error: refusing to overwrite files in existing profile directory: %s\n' \
    "$profile_dir" >&2
  exit 2
fi
clipboard_failure_shim="$profile_dir/clipboard-fail-file-offer.so"
if [[ "$mode" == cut-failure ]] &&
    ! cc -shared -fPIC \
      -I"$workspace_root/plainroot-wayland/include" \
      "$editor_root/scripts/clipboard-fail-file-offer.c" \
      -o "$clipboard_failure_shim"; then
  printf 'error: could not build the clipboard failure profile shim\n' >&2
  exit 1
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
  PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_MEMORY_BASELINE=1
  PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN=1
  "PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN_MS=$baseline_settle_ms"
  "XDG_STATE_HOME=$profile_dir/state"
)
mkdir -p -- "$profile_dir/state"
if [[ "$mode" == cancel ]]; then
  mkdir -p -- "$profile_dir/cache"
  editor_environment+=("XDG_CACHE_HOME=$profile_dir/cache")
fi
if [[ "$mode" == cut-failure ]]; then
  editor_environment+=("LD_PRELOAD=$clipboard_failure_shim${LD_PRELOAD:+:$LD_PRELOAD}")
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
if [[ "$mode" == cut || "$mode" == cut-failure ]]; then
  key=X
else
  key=C
fi
hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" dispatch \
  "hl.dsp.send_shortcut({ mods = 'CTRL', key = '$key', window = 'address:$window_address' })" \
  >/dev/null

reader_completed=0
document_became_empty_ns=0
if [[ "$mode" == cut-failure ]]; then
  failure_profile_line=""
  for ((attempt = 0; attempt < 600; ++attempt)); do
    if rg -q 'plainroot-clipboard-failure-shim injected' "$editor_log"; then
      failure_profile_line="$(rg 'op=clipboard-result cut=1 accepted=0 ' \
        "$editor_log" || true)"
      if [[ -n "$failure_profile_line" ]] &&
          rg -q -F "stream_succeeded=1 stream_bytes=$expected_bytes expected_bytes=$expected_bytes toolkit_offer_attempted=1 toolkit_offer_succeeded=0 dirty=0 selection_valid=1 selection_bytes=$expected_bytes" \
            <<<"$failure_profile_line"; then
        break
      fi
    fi
    if ! kill -0 "$editor_pid" 2>/dev/null; then
      cat -- "$editor_log" >&2
      printf 'error: editor exited during the injected Cut failure\n' >&2
      exit 1
    fi
    sleep 0.05
  done
  if [[ -z "$failure_profile_line" ]] ||
      ! rg -q -F "stream_succeeded=1 stream_bytes=$expected_bytes expected_bytes=$expected_bytes toolkit_offer_attempted=1 toolkit_offer_succeeded=0 dirty=0 selection_valid=1 selection_bytes=$expected_bytes" \
        <<<"$failure_profile_line"; then
    cat -- "$editor_log" >&2
    printf 'error: failed Cut changed state or did not reach the injected offer failure\n' >&2
    exit 1
  fi
  if ! timeout 5s wl-paste \
        --type application/x-plainroot-profile-sentinel --no-newline \
        >"$clipboard_temp" 2>/dev/null ||
      ! cmp --silent -- "$sentinel_file" "$clipboard_temp"; then
    printf 'error: failed Cut changed the existing clipboard owner\n' >&2
    exit 1
  fi
  rm -f -- "$clipboard_temp"
  if ! kill -0 "$editor_pid" 2>/dev/null ||
      ! cmp --silent -- "$fixture" "$working_file"; then
    printf 'error: failed Cut changed or terminated the editor document\n' >&2
    exit 1
  fi
  failure_result_ns="$(date +%s%N)"
  reader_completed=1
elif [[ "$mode" == cancel ]]; then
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

if [[ "$mode" != cut-failure ]]; then
  actual_bytes="$(stat -c '%s' -- "$clipboard_file")"
  actual_sha256="$(sha256sum -- "$clipboard_file" | awk '{print $1}')"
  if [[ "$actual_bytes" != "$expected_bytes" ]] ||
      ! cmp --silent -- "$fixture" "$clipboard_file" ||
      [[ "$actual_sha256" != "$expected_sha256" ]]; then
    printf 'error: external clipboard content does not exactly match the fixture\n' >&2
    exit 1
  fi
fi

if [[ "$mode" == copy || "$mode" == cancel || "$mode" == cut-failure ]]; then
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
kill -TERM "$editor_pid"
wait "$editor_pid" || true
editor_pid=""
wait "$sampler_pid"
sampler_pid=""

baseline_line_count="$(rg -c 'op=process-memory stage=empty-editor-baseline' "$editor_log" || true)"
open_request_line_count="$(rg -c 'op=initial-open-request ' "$editor_log" || true)"
window_ready_line_count="$(rg -c 'op=window-ready ' "$editor_log" || true)"
first_frame_line_count="$(rg -c 'op=first-window-frame-presented ' "$editor_log" || true)"
if [[ "$baseline_line_count" != 1 || "$open_request_line_count" != 1 ||
      "$window_ready_line_count" != 1 || "$first_frame_line_count" != 1 ]]; then
  cat -- "$editor_log" >&2
  printf 'error: missing settled empty-editor baseline or first-frame evidence\n' >&2
  exit 1
fi
baseline_line="$(rg 'op=process-memory stage=empty-editor-baseline' "$editor_log")"
open_request_line="$(rg 'op=initial-open-request ' "$editor_log")"
window_ready_line="$(rg 'op=window-ready ' "$editor_log")"
first_frame_line="$(rg 'op=first-window-frame-presented ' "$editor_log")"
profile_field() {
  local line=$1 key=$2
  printf '%s\n' "$line" | tr ' ' '\n' | awk -F= -v key="$key" \
    '$1 == key { print $2; exit }'
}
baseline_private_kib="$(profile_field "$baseline_line" private_kib)"
baseline_success="$(profile_field "$baseline_line" success)"
open_request_ns="$(profile_field "$open_request_line" monotonic_ns)"
window_ready_ns="$(profile_field "$window_ready_line" monotonic_ns)"
first_frame_ns="$(profile_field "$first_frame_line" presented_monotonic_ns)"
if [[ ! "$baseline_private_kib" =~ ^[0-9]+$ ||
      "$baseline_success" != 1 || ! "$open_request_ns" =~ ^[0-9]+$ ||
      ! "$window_ready_ns" =~ ^[0-9]+$ || ! "$first_frame_ns" =~ ^[0-9]+$ ]]; then
  printf 'error: memory baseline or first-window timestamps are invalid\n' >&2
  exit 1
fi
minimum_settled_ns=$((10#$baseline_settle_ms * 1000000))
if ((open_request_ns - window_ready_ns < minimum_settled_ns)) ||
    ((first_frame_ns >= open_request_ns)); then
  printf 'error: empty-editor baseline was not settled before document open\n' >&2
  exit 1
fi
IFS=$'\t' read -r profile_samples_after_open profile_rss_peak_kib \
  profile_pss_peak_kib profile_private_peak_kib profile_vmhwm_peak_kib < <(
  awk -F '\t' -v start_ns="$open_request_ns" '
    NR == 1 { next }
    $1 + 0 >= start_ns + 0 {
      samples++
      for (column = 3; column <= 6; ++column)
        if ($column + 0 > peak[column]) peak[column] = $column + 0
    }
    END {
      if (samples == 0) exit 1
      printf "%d\t%d\t%d\t%d\t%d\n", samples, peak[3], peak[4], peak[5], peak[6]
    }
  ' "$memory_samples"
) || {
  printf 'error: memory sampler collected no samples after the document open request\n' >&2
  exit 1
}
for value in "$profile_rss_peak_kib" "$profile_pss_peak_kib" \
  "$profile_private_peak_kib" "$profile_vmhwm_peak_kib"; do
  if [[ ! "$value" =~ ^[0-9]+$ ]]; then
    printf 'error: post-open memory sample data is invalid\n' >&2
    exit 1
  fi
done
additional_private_peak_kib=$((profile_private_peak_kib - baseline_private_kib))
if ((additional_private_peak_kib < 0)); then
  additional_private_peak_kib=0
fi
memory_budget_kib=$((64 * 1024))
memory_budget_margin_kib=$((memory_budget_kib - additional_private_peak_kib))
if ((memory_budget_margin_kib < 0)); then
  memory_budget_margin_kib=0
fi
{
  printf 'baseline_stage\tempty-editor-after-window-settle\n'
  printf 'profile_window_start\tinitial-open-request\n'
  printf 'profile_window_samples\t%s\n' "$profile_samples_after_open"
  printf 'measure\tbaseline_kib\tpost_open_sampled_peak_kib\tdelta_kib\n'
  printf 'private\t%s\t%s\t%s\n' "$baseline_private_kib" \
    "$profile_private_peak_kib" \
    "$((profile_private_peak_kib - baseline_private_kib))"
  printf '\nprivate_budget_kib\tadditional_private_peak_kib\tmargin_kib\n'
  printf '%s\t%s\t%s\n' "$memory_budget_kib" \
    "$additional_private_peak_kib" "$memory_budget_margin_kib"
} >"$memory_comparison"
{
  if [[ "$mode" == cut-failure ]]; then
    printf 'mode=%s\nresult=cut-failure-preserved\n' "$mode"
    printf 'source_bytes=%s\nsource_sha256=%s\n' \
      "$expected_bytes" "$expected_sha256"
    printf 'cut_failure_injected=1\nclipboard_owner_preserved_after_failure=1\n'
    printf 'document_unchanged_after_failure=1\neditor_dirty_after_failure=0\n'
    printf 'selection_preserved_after_failure=1\n'
    printf 'selection_bytes_after_failure=%s\n' "$expected_bytes"
    printf 'cut_failure_request_to_result_ms=%s\n' \
      "$(((failure_result_ns - request_ns) / 1000000))"
  else
    printf 'mode=%s\nresult=exact-match\n' "$mode"
    printf 'source_bytes=%s\nclipboard_bytes=%s\n' "$expected_bytes" "$actual_bytes"
    printf 'source_sha256=%s\nclipboard_sha256=%s\n' "$expected_sha256" "$actual_sha256"
    printf 'external_reader_ms=%s\n' "$(((read_finished_ns - request_ns) / 1000000))"
  fi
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
  printf 'empty_editor_private_baseline_kib=%s\n' "$baseline_private_kib"
  printf 'post_open_private_peak_kib=%s\n' "$profile_private_peak_kib"
  printf 'additional_private_peak_kib=%s\n' "$additional_private_peak_kib"
  printf 'private_memory_budget_kib=%s\n' "$memory_budget_kib"
  printf 'private_memory_margin_kib=%s\n' "$memory_budget_margin_kib"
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
cat -- "$memory_summary"
