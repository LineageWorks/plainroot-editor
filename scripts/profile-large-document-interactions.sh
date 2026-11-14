#!/usr/bin/env bash
set -Eeuo pipefail

usage() {
  printf 'Usage: %s OUTPUT_DIR EDITOR FIXTURE [ACTIONS [EDIT_BYTES]]\n' "${0##*/}" >&2
}

if (($# < 3 || $# > 5)); then
  usage
  exit 2
fi

output_dir=$1
editor=$2
fixture=$3
actions=${4:-1000}
edit_bytes=${5:-4096}
sample_interval_ms=${PLAINROOT_EDITOR_MEMORY_SAMPLE_INTERVAL_MS:-25}
timeout_seconds=${PLAINROOT_EDITOR_PROFILE_TIMEOUT_SECONDS:-600}
workspace_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)
memory_sampler="$workspace_root/plainroot-editor/scripts/sample-large-document-process-memory.py"
source "$workspace_root/plainroot-editor/scripts/profile-runtime-env.sh"

if [[ -z "${PLAINROOT_DEBUG_SESSION_LOG:-}" ||
      -z "${HYPRLAND_INSTANCE_SIGNATURE:-}" ||
      -z "${WAYLAND_DISPLAY:-}" ]]; then
  printf 'error: run this profile as a consumer of just debug-session\n' >&2
  exit 2
fi
if [[ ! "$actions" =~ ^[1-9][0-9]*$ ]] || ((10#$actions > 100000)); then
  printf 'error: ACTIONS must be between 1 and 100000\n' >&2
  exit 2
fi
if [[ ! "$edit_bytes" =~ ^[1-9][0-9]*$ ]] || ((10#$edit_bytes > 4096)); then
  printf 'error: EDIT_BYTES must be between 1 and 4096\n' >&2
  exit 2
fi
if [[ ! "$sample_interval_ms" =~ ^[1-9][0-9]*$ ]]; then
  printf 'error: PLAINROOT_EDITOR_MEMORY_SAMPLE_INTERVAL_MS must be positive milliseconds\n' >&2
  exit 2
fi
if [[ ! "$timeout_seconds" =~ ^[1-9][0-9]*$ ]]; then
  printf 'error: PLAINROOT_EDITOR_PROFILE_TIMEOUT_SECONDS must be positive seconds\n' >&2
  exit 2
fi
if [[ ! -x "$editor" ]]; then
  printf 'error: editor executable not found: %s\n' "$editor" >&2
  exit 2
fi
if [[ ! -f "$fixture" ]]; then
  printf 'error: fixture not found: %s\n' "$fixture" >&2
  exit 2
fi
if ! command -v hyprctl >/dev/null 2>&1; then
  printf "error: hyprctl is required to close this profile's nested session\n" >&2
  exit 2
fi

mkdir -p -- "$output_dir"
output_dir=$(cd -- "$output_dir" && pwd -P)
for output in editor.log process-memory.tsv runtime-libraries.txt fixture.sha256 \
  memory-comparison.tsv profile-status.txt; do
  if [[ -e "$output_dir/$output" ]]; then
    printf 'error: refusing to overwrite %s\n' "$output_dir/$output" >&2
    exit 2
  fi
done
mkdir -p -- "$output_dir/profile-state"

editor_pid=''
sampler_pid=''
watchdog_pid=''
profile_status=1

exit_profile_session() {
  if [[ -n "$editor_pid" ]] && kill -0 "$editor_pid" 2>/dev/null; then
    kill -TERM "$editor_pid" 2>/dev/null || true
    wait "$editor_pid" 2>/dev/null || true
  fi
  if [[ -n "$watchdog_pid" ]]; then
    kill "$watchdog_pid" 2>/dev/null || true
    wait "$watchdog_pid" 2>/dev/null || true
  fi
  if [[ -n "$sampler_pid" ]]; then
    wait "$sampler_pid" 2>/dev/null || true
  fi
  hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" \
    eval "hl.dispatch(hl.dsp.exit())" \
    >"$output_dir/session-exit.log" 2>&1 || true
}
trap exit_profile_session EXIT

editor_real_path=$(readlink -f -- "$editor")
if [[ "$editor_real_path" != "$workspace_root"/build/* ]]; then
  printf 'error: this interaction profile requires a workspace-build editor: %s\n' \
    "$editor_real_path" >&2
  exit 1
fi
plainroot_editor_prepare_profile_runtime "$editor_real_path" \
  "$workspace_root" "$output_dir"
if ! grep -Fxq 'mode=workspace' "$output_dir/runtime-libraries.txt"; then
  printf 'error: profile did not resolve workspace-built Plainroot libraries\n' >&2
  exit 1
fi

sha256sum -- "$fixture" >"$output_dir/fixture.sha256"
printf 'Starting %s actions with %s-byte edits on %s\n' \
  "$actions" "$edit_bytes" "$fixture"
printf 'Workspace Plainroot libraries are recorded in %s/runtime-libraries.txt\n' \
  "$output_dir"

env PLAINROOT_EDITOR_LARGE_DOCUMENTS=1 \
    PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1 \
    PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_MEMORY_BASELINE=1 \
    PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_INTERACTIONS="$actions" \
    PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_EDIT_BYTES="$edit_bytes" \
    PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_PRESENTATIONS=1 \
    XDG_STATE_HOME="$output_dir/profile-state" \
    "$editor" "$fixture" >"$output_dir/editor.log" 2>&1 &
editor_pid=$!
python3 "$memory_sampler" "$editor_pid" "$output_dir/process-memory.tsv" \
  --interval-ms "$sample_interval_ms" \
  >"$output_dir/memory-sampler.log" 2>&1 &
sampler_pid=$!
(
  sleep "$timeout_seconds"
  printf 'profile timeout after %s seconds\n' "$timeout_seconds" \
    >>"$output_dir/editor.log"
  kill -TERM "$editor_pid" 2>/dev/null || true
) &
watchdog_pid=$!

set +e
wait "$editor_pid"
profile_status=$?
set -e
editor_pid=''

kill "$watchdog_pid" 2>/dev/null || true
wait "$watchdog_pid" 2>/dev/null || true
watchdog_pid=''

set +e
wait "$sampler_pid"
sampler_status=$?
set -e
sampler_pid=''

sha256sum --check --status "$output_dir/fixture.sha256" || {
  printf 'error: editor profile modified the source fixture\n' >&2
  exit 1
}
if ((profile_status != 0)); then
  printf 'error: editor profile exited with status %s\n' "$profile_status" >&2
  tail -n 80 "$output_dir/editor.log" >&2
  exit "$profile_status"
fi
if ((sampler_status != 0)); then
  printf 'error: process memory sampler exited with status %s\n' \
    "$sampler_status" >&2
  cat "$output_dir/memory-sampler.log" >&2
  exit 1
fi

baseline_line_count=$(grep -Fc \
  'op=process-memory stage=empty-editor-baseline' "$output_dir/editor.log" || true)
if ((baseline_line_count != 1)); then
  printf 'error: expected one same-process empty-editor memory snapshot, found %s\n' \
    "$baseline_line_count" >&2
  exit 1
fi
baseline_line=$(grep -F \
  'op=process-memory stage=empty-editor-baseline' "$output_dir/editor.log")
profile_field() {
  local line=$1 key=$2
  printf '%s\n' "$line" | tr ' ' '\n' | awk -F= -v key="$key" \
    '$1 == key { print $2; exit }'
}
baseline_rss_kib=$(profile_field "$baseline_line" rss_kib)
baseline_pss_kib=$(profile_field "$baseline_line" pss_kib)
baseline_private_kib=$(profile_field "$baseline_line" private_kib)
baseline_vmhwm_kib=$(profile_field "$baseline_line" vmhwm_kib)
profile_rss_peak_kib=$(awk -F '\t' 'NR == 2 { print $4; exit }' \
  "$output_dir/process-memory.summary.tsv")
profile_pss_peak_kib=$(awk -F '\t' 'NR == 2 { print $5; exit }' \
  "$output_dir/process-memory.summary.tsv")
profile_private_peak_kib=$(awk -F '\t' 'NR == 2 { print $6; exit }' \
  "$output_dir/process-memory.summary.tsv")
profile_vmhwm_peak_kib=$(awk -F '\t' 'NR == 2 { print $7; exit }' \
  "$output_dir/process-memory.summary.tsv")
for value in "$baseline_rss_kib" "$baseline_pss_kib" \
  "$baseline_private_kib" "$baseline_vmhwm_kib" \
  "$profile_rss_peak_kib" "$profile_pss_peak_kib" \
  "$profile_private_peak_kib" "$profile_vmhwm_peak_kib"; do
  if [[ ! "$value" =~ ^[0-9]+$ ]]; then
    printf 'error: missing same-process memory data in profile log or sampler summary\n' >&2
    exit 1
  fi
done
private_peak_delta_kib=$((profile_private_peak_kib - baseline_private_kib))
if ((private_peak_delta_kib > 0)); then
  additional_private_peak_kib=$private_peak_delta_kib
else
  additional_private_peak_kib=0
fi
memory_budget_kib=$((64 * 1024))
memory_budget_margin_kib=$((memory_budget_kib - additional_private_peak_kib))
if ((memory_budget_margin_kib < 0)); then
  memory_budget_margin_kib=0
fi
{
  printf 'measure\tbaseline_kib\tprofile_sampled_peak_kib\tdelta_kib\n'
  printf 'rss\t%s\t%s\t%s\n' \
    "$baseline_rss_kib" "$profile_rss_peak_kib" \
    "$((profile_rss_peak_kib - baseline_rss_kib))"
  printf 'pss\t%s\t%s\t%s\n' \
    "$baseline_pss_kib" "$profile_pss_peak_kib" \
    "$((profile_pss_peak_kib - baseline_pss_kib))"
  printf 'private\t%s\t%s\t%s\n' \
    "$baseline_private_kib" "$profile_private_peak_kib" \
    "$private_peak_delta_kib"
  printf 'vmhwm\t%s\t%s\t%s\n' \
    "$baseline_vmhwm_kib" "$profile_vmhwm_peak_kib" \
    "$((profile_vmhwm_peak_kib - baseline_vmhwm_kib))"
  printf '\nprivate_budget_kib\tadditional_private_peak_kib\tmargin_kib\n'
  printf '%s\t%s\t%s\n' "$memory_budget_kib" \
    "$additional_private_peak_kib" "$memory_budget_margin_kib"
} >"$output_dir/memory-comparison.tsv"

expected_navigation=$(((10#$actions + 1) / 2))
expected_edits=$((10#$actions / 2))
navigation_samples=$(grep -c \
  'op=interaction-sample .*kind=navigation .*success=1' \
  "$output_dir/editor.log" || true)
edit_samples=$(grep -c \
  'op=interaction-sample .*kind=edit .*success=1' \
  "$output_dir/editor.log" || true)
summary_line=$(grep -F \
  "op=interaction-summary requested=$actions completed=$actions" \
  "$output_dir/editor.log" || true)
profile_complete=1
if [[ -z "$summary_line" ]]; then
  profile_complete=0
fi
if ((navigation_samples != expected_navigation || edit_samples != expected_edits)); then
  profile_complete=0
fi
if ((profile_complete == 0)); then
  printf 'error: interaction profile incomplete (navigation=%s/%s edits=%s/%s)\n' \
    "$navigation_samples" "$expected_navigation" \
    "$edit_samples" "$expected_edits" >&2
  tail -n 80 "$output_dir/editor.log" >&2
  exit 1
fi
tracked_memory_line=$(grep -F \
  'op=retained-memory stage=interaction-complete' \
  "$output_dir/editor.log" || true)
if [[ -z "$tracked_memory_line" ]]; then
  printf 'error: completion-time editor capacity report is missing\n' >&2
  exit 1
fi

printf 'Interaction profile passed: navigation=%s edits=%s\n' \
  "$navigation_samples" "$edit_samples"
printf '%s\n' "$tracked_memory_line"
printf 'Process memory summary: %s/process-memory.summary.tsv\n' "$output_dir"
printf 'Same-process baseline private memory: %s KiB\n' \
  "$baseline_private_kib"
printf 'Sampled private-memory growth: %s KiB (64 MiB budget margin: %s KiB)\n' \
  "$additional_private_peak_kib" "$memory_budget_margin_kib"
printf 'Profile log: %s/editor.log\n' "$output_dir"
printf 'status=passed\n' >"$output_dir/profile-status.txt"
