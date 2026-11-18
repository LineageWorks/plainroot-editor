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
baseline_settle_ms=${PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN_MS:-500}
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
if [[ ! "$baseline_settle_ms" =~ ^[1-9][0-9]*$ ]] ||
    ((10#$baseline_settle_ms > 5000)); then
  printf 'error: PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN_MS must be between 1 and 5000\n' >&2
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
  memory-comparison.tsv profile-status.txt single-line-saved.txt interaction-latency.tsv \
  verified-edit-frames.tsv; do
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
    PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN=1 \
    PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN_MS="$baseline_settle_ms" \
    PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_INTERACTIONS="$actions" \
    PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_EDIT_BYTES="$edit_bytes" \
    PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_INTERACTION_SAVE="$output_dir/single-line-saved.txt" \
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

if grep -Eq 'op=interaction-start .* lines=1 ' "$output_dir/editor.log"; then
  grep -Fq 'op=interaction-save success=1' "$output_dir/editor.log" || {
    printf 'error: single-line profile did not save the edited document\n' >&2
    exit 1
  }
  python3 - "$fixture" "$output_dir/single-line-saved.txt" "$actions" "$edit_bytes" <<'PY'
import os
import sys

fixture, saved, actions, edit_bytes = sys.argv[1:]
size = os.stat(fixture).st_size
window_bytes = 6144
offsets = (2 * window_bytes, size // 2, size - 2 * window_bytes)
edit_count = int(actions) // 2
edit_bytes = int(edit_bytes)

with open(fixture, "rb") as original, open(saved, "rb") as actual:
    replacements = []
    for region, offset in enumerate(offsets):
        visits = (edit_count + 2 - region) // 3
        if visits:
            original.seek(offset)
            first = original.read(1)
            first_edit = b"y" if first == b"x" else b"x"
            last_edit = first_edit if visits % 2 else (b"x" if first_edit == b"y" else b"y")
            replacements.append((offset, last_edit * edit_bytes))

    original.seek(0)
    start = 0
    while chunk := original.read(1024 * 1024):
        expected = bytearray(chunk)
        end = start + len(expected)
        for offset, replacement in replacements:
            overlap_start = max(start, offset)
            overlap_end = min(end, offset + len(replacement))
            if overlap_start < overlap_end:
                expected[overlap_start - start:overlap_end - start] = (
                    replacement[overlap_start - offset:overlap_end - offset]
                )
        if actual.read(len(expected)) != expected:
            raise SystemExit(f"error: saved document differs in byte range [{start}, {end})")
        start = end
    if actual.read(1):
        raise SystemExit("error: saved document contains extra bytes")
print(f"single_line_exact_saved_bytes={size} edits={edit_count}")
PY
  if [[ "${PLAINROOT_PROFILE_RENDER_COMMAND_DIFF:-0}" == 1 ]] &&
      ((10#$actions >= 2)); then
    python3 "$workspace_root/plainroot-editor/scripts/correlate-large-document-edit-frames.py" \
      "$output_dir/editor.log" "$((10#$actions / 2))" >"$output_dir/verified-edit-frames.tsv" || {
      printf 'error: verified edit-frame trace is incomplete; enable PLAINROOT_PROFILE_RENDER=1\n' >&2
      exit 1
    }
    tail -n 1 "$output_dir/verified-edit-frames.tsv"
  fi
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
window_ready_line_count=$(grep -Fc \
  'op=window-ready ' "$output_dir/editor.log" || true)
open_request_line_count=$(grep -Fc \
  'op=initial-open-request ' "$output_dir/editor.log" || true)
if ((window_ready_line_count != 1 || open_request_line_count != 1)); then
  printf 'error: expected one settled window and one initial open request (ready=%s open=%s)\n' \
    "$window_ready_line_count" "$open_request_line_count" >&2
  tail -n 80 "$output_dir/editor.log" >&2
  exit 1
fi
window_ready_line=$(grep -F 'op=window-ready ' "$output_dir/editor.log")
open_request_line=$(grep -F 'op=initial-open-request ' "$output_dir/editor.log")
profile_field() {
  local line=$1 key=$2
  printf '%s\n' "$line" | tr ' ' '\n' | awk -F= -v key="$key" \
    '$1 == key { print $2; exit }'
}
baseline_rss_kib=$(profile_field "$baseline_line" rss_kib)
baseline_pss_kib=$(profile_field "$baseline_line" pss_kib)
baseline_private_kib=$(profile_field "$baseline_line" private_kib)
baseline_vmhwm_kib=$(profile_field "$baseline_line" vmhwm_kib)
baseline_success=$(profile_field "$baseline_line" success)
window_ready_ns=$(profile_field "$window_ready_line" monotonic_ns)
open_request_ns=$(profile_field "$open_request_line" monotonic_ns)
if [[ ! "$window_ready_ns" =~ ^[0-9]+$ ||
      ! "$open_request_ns" =~ ^[0-9]+$ ||
      "$baseline_success" != 1 ]]; then
  printf 'error: empty-editor memory snapshot or startup timestamps are invalid\n' >&2
  tail -n 80 "$output_dir/editor.log" >&2
  exit 1
fi
settled_duration_ns=$((open_request_ns - window_ready_ns))
minimum_settled_duration_ns=$((10#$baseline_settle_ms * 1000000))
if ((settled_duration_ns < minimum_settled_duration_ns)); then
  printf 'error: empty-editor baseline was not delayed after window readiness\n' >&2
  tail -n 80 "$output_dir/editor.log" >&2
  exit 1
fi
first_presented_line=$(grep -m 1 -F \
  'op=first-window-frame-presented ' "$output_dir/editor.log" || true)
if [[ -n "$first_presented_line" ]]; then
  first_presented_ns=$(profile_field "$first_presented_line" presented_monotonic_ns)
  if [[ "$first_presented_ns" =~ ^[0-9]+$ ]] &&
      ((first_presented_ns > 0 && first_presented_ns >= open_request_ns)); then
    printf 'error: initial open started before the first presented editor frame\n' >&2
    tail -n 80 "$output_dir/editor.log" >&2
    exit 1
  fi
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
  ' "$output_dir/process-memory.tsv"
) || {
  printf 'error: process sampler collected no samples after the open request\n' >&2
  exit 1
}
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
  printf 'baseline_stage\tempty-editor-after-window-settle\n'
  printf 'profile_window_start\tinitial-open-request\n'
  printf 'profile_window_samples\t%s\n' "$profile_samples_after_open"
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

pending_view_edit_enabled=0
case "${PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_PENDING_VIEW_EDIT:-0}" in
  1|true) pending_view_edit_enabled=1 ;;
esac

if ((!pending_view_edit_enabled)); then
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
  LC_ALL=C awk -v nav="$expected_navigation" -v edits="$expected_edits" '
    BEGIN {
      split("navigation edit presented-navigation presented-edit", kinds)
      printf "kind\tsamples\tp95_ms\tp99_ms\ttarget_p95_ms\ttarget_p99_ms\tresult\n"
    }
    /op=interaction-percentiles / {
      delete fields
      for (i = 1; i <= NF; i++) {
        split($i, field, "=")
        fields[field[1]] = field[2]
      }
      kind = fields["kind"]
      samples[kind] = fields["samples"]
      p95[kind] = fields["p95_ms"]
      p99[kind] = fields["p99_ms"]
      reports[kind]++
    }
    END {
      for (i = 1; i <= 4; i++) {
        kind = kinds[i]
        expected = i % 2 ? nav : edits
        limit95 = i <= 2 ? 16.7 : 50
        limit99 = i <= 2 ? 33.4 : 66.7
        if (!expected) continue
        if (reports[kind] != 1 || samples[kind] != expected ||
            p95[kind] !~ /^[0-9]+([.][0-9]+)?$/ ||
            p99[kind] !~ /^[0-9]+([.][0-9]+)?$/)
          result = "incomplete"
        else if (p95[kind] + 0 > limit95 || p99[kind] + 0 > limit99)
          result = "failed"
        else
          result = "within-target"
        printf "%s\t%d\t%s\t%s\t%.1f\t%.1f\t%s\n", kind, samples[kind],
          p95[kind], p99[kind], limit95, limit99, result
      }
    }
  ' "$output_dir/editor.log" >"$output_dir/interaction-latency.tsv"
  cat -- "$output_dir/interaction-latency.tsv"
else
  pending_noneditable_guard_count=$(grep -Fc \
    'op=pending-view-input-guard result=pass viewport_editable=0' \
    "$output_dir/editor.log" || true)
  pending_editable_guard_count=$(grep -Fc \
    'op=pending-view-input-guard result=pass viewport_editable=1' \
    "$output_dir/editor.log" || true)
  pending_start_count=$(grep -Fc \
    'op=pending-view-edit-start' "$output_dir/editor.log" || true)
  pending_result_count=$(grep -Fc \
    'op=pending-view-edit-result success=1 viewport_match=1' \
    "$output_dir/editor.log" || true)
  pending_start_line=$(grep -F \
    'op=pending-view-edit-start' "$output_dir/editor.log" || true)
  if ((pending_noneditable_guard_count != 1 ||
       pending_editable_guard_count != 1 || pending_start_count != 1 ||
       pending_result_count != 1)) ||
      [[ "$(profile_field "$pending_start_line" index_complete)" != 0 ||
         "$(profile_field "$pending_start_line" viewport_pending)" != 1 ||
         "$(profile_field "$pending_start_line" viewport_editable)" != 1 ]]; then
    printf 'error: edit was not submitted in an editable pending viewport\n' >&2
    tail -n 80 "$output_dir/editor.log" >&2
    exit 1
  fi
  pending_bytes_scanned=$(profile_field "$pending_start_line" bytes_scanned)
  pending_source_bytes=$(profile_field "$pending_start_line" source_bytes)
  if [[ ! "$pending_bytes_scanned" =~ ^[0-9]+$ ||
        ! "$pending_source_bytes" =~ ^[0-9]+$ ]] ||
      ((pending_bytes_scanned > pending_source_bytes)); then
    printf 'error: pending-viewport edit has invalid scan progress\n' >&2
    tail -n 80 "$output_dir/editor.log" >&2
    exit 1
  fi
  grep -F 'op=pending-view-input-guard' "$output_dir/editor.log"
  printf 'Pending-viewport edit profile passed before index completion.\n'
  grep -F 'op=pending-view-edit-result' "$output_dir/editor.log"
fi
printf 'Process memory summary: %s/process-memory.summary.tsv\n' "$output_dir"
printf 'Settled empty-editor baseline private memory: %s KiB\n' \
  "$baseline_private_kib"
printf 'Post-open sampled private-memory growth: %s KiB (%s samples; 64 MiB budget margin: %s KiB)\n' \
  "$additional_private_peak_kib" "$profile_samples_after_open" \
  "$memory_budget_margin_kib"
printf 'Profile log: %s/editor.log\n' "$output_dir"
printf 'status=passed\n' >"$output_dir/profile-status.txt"
