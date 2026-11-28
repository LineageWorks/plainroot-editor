#!/usr/bin/env bash
set -Eeuo pipefail

EDITOR_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
WORKSPACE_ROOT="$(cd -- "$EDITOR_ROOT/.." && pwd -P)"
source "$WORKSPACE_ROOT/scripts/workspace-paths.sh"
BUILD_ROOT="$(workspace_build_root "$WORKSPACE_ROOT")"
source "$EDITOR_ROOT/scripts/profile-runtime-env.sh"
EDITOR="${PLAINROOT_EDITOR_BINARY:-${PLAINROOT_EDITOR_BIN:-$BUILD_ROOT/plainroot-editor/plainroot-editor}}"
if [[ "$EDITOR" != /* ]]; then
  EDITOR="$WORKSPACE_ROOT/$EDITOR"
fi
EDITOR_LAUNCHER="${PLAINROOT_EDITOR_PROFILE_LAUNCHER:-$EDITOR}"
PROFILE_DIR="${PLAINROOT_LINE_WINDOW_PROFILE_DIR:-$BUILD_ROOT/large-document-measurements/line-window-profile}"
if [[ "$PROFILE_DIR" != /* ]]; then
  PROFILE_DIR="$WORKSPACE_ROOT/$PROFILE_DIR"
fi
PROFILE_RUNS="${PLAINROOT_LINE_WINDOW_PROFILE_RUNS:-30}"
PROFILE_MIB="${PLAINROOT_LINE_WINDOW_PROFILE_MIB:-16}"
PROFILE_MIXED_SCRIPT="${PLAINROOT_LINE_WINDOW_PROFILE_MIXED_SCRIPT:-0}"
UNICODE_STRESS="${PLAINROOT_LINE_WINDOW_PROFILE_UNICODE_STRESS:-0}"
REQUIRE_SOURCE_BIDI="${PLAINROOT_LINE_WINDOW_PROFILE_REQUIRE_SOURCE_BIDI:-0}"
SOURCE_BIDI_DURING_INDEX="${PLAINROOT_LINE_WINDOW_PROFILE_SOURCE_BIDI_DURING_INDEX:-0}"
POST_EDIT_SOURCE_BIDI="${PLAINROOT_LINE_WINDOW_PROFILE_POST_EDIT_SOURCE_BIDI:-0}"
REQUIRE_PRESENTATIONS="${PLAINROOT_LINE_WINDOW_PROFILE_REQUIRE_PRESENTATIONS:-0}"
WAIT_FOR_INDEX="${PLAINROOT_LINE_WINDOW_PROFILE_WAIT_FOR_INDEX:-0}"
PROFILE_SEEK="${PLAINROOT_LINE_WINDOW_PROFILE_SEEK:-0}"
PROFILE_SEEK_INPUT="${PLAINROOT_LINE_WINDOW_PROFILE_SEEK_INPUT:-keyboard}"
PROFILE_SEEK_CARET_INPUT="${PLAINROOT_LINE_WINDOW_PROFILE_SEEK_CARET_INPUT:-widget}"
PROFILE_POINTER_DRAG="${PLAINROOT_LINE_WINDOW_PROFILE_POINTER_DRAG:-0}"
PROFILE_KEY_INPUT="${PLAINROOT_LINE_WINDOW_PROFILE_KEY_INPUT:-none}"
MEMORY_BASELINE="${PLAINROOT_LINE_WINDOW_PROFILE_MEMORY_BASELINE:-0}"
SAMPLE_INTERVAL_MS="${PLAINROOT_LINE_WINDOW_MEMORY_INTERVAL_MS:-${PLAINROOT_LINE_WINDOW_SAVE_MEMORY_INTERVAL_MS:-25}}"
REQUIRE_EARLY_INDEX="${PLAINROOT_LINE_WINDOW_REQUIRE_EARLY_INDEX:-0}"
EDITABLE_WINDOW_BYTES=6144
FIXTURE_DIR="$PROFILE_DIR/fixtures"
FIXTURE="$FIXTURE_DIR/oversized-single-line.txt"
LOG_DIR="$PROFILE_DIR/runs"

if [[ ! -x "$EDITOR" ]]; then
  printf 'error: editor is not built: %s\n' "$EDITOR" >&2
  exit 2
fi
if [[ ! -x "$EDITOR_LAUNCHER" ]]; then
  printf 'error: profile editor launcher is not executable: %s\n' \
    "$EDITOR_LAUNCHER" >&2
  exit 2
fi
plainroot_editor_prepare_profile_runtime "$EDITOR" "$WORKSPACE_ROOT" "$PROFILE_DIR"
if [[ "$EDITOR_LAUNCHER" != "$EDITOR" ]]; then
  printf 'profile_editor_launcher=%s\n' "$EDITOR_LAUNCHER" \
    >> "$PROFILE_DIR/runtime-libraries.txt"
fi
if [[ ! "$PROFILE_RUNS" =~ ^[1-9][0-9]*$ ||
      ! "$PROFILE_MIB" =~ ^[1-9][0-9]*$ ||
      ! "$SAMPLE_INTERVAL_MS" =~ ^[0-9]+([.][0-9]+)?$ ||
      ! "$REQUIRE_EARLY_INDEX" =~ ^[01]$ ||
      ! "$PROFILE_MIXED_SCRIPT" =~ ^[01]$ ||
      ! "$UNICODE_STRESS" =~ ^[01]$ ||
      ! "$REQUIRE_SOURCE_BIDI" =~ ^[01]$ ||
      ! "$SOURCE_BIDI_DURING_INDEX" =~ ^[01]$ ||
      ! "$POST_EDIT_SOURCE_BIDI" =~ ^[01]$ ||
      ! "$REQUIRE_PRESENTATIONS" =~ ^[01]$ ||
      ! "$WAIT_FOR_INDEX" =~ ^[01]$ ||
      ! "$PROFILE_SEEK" =~ ^[01]$ ||
      ! "$PROFILE_POINTER_DRAG" =~ ^[01]$ ||
      ! "$MEMORY_BASELINE" =~ ^[01]$ ]]; then
  printf 'error: runs and fixture size must be positive integers; memory sampling interval must be numeric; profile flags must be 0 or 1\n' >&2
  exit 2
fi
if [[ "$PROFILE_SEEK_INPUT" != keyboard && "$PROFILE_SEEK_INPUT" != pointer &&
      "$PROFILE_SEEK_INPUT" != compositor ]]; then
  printf 'error: slider seek input must be keyboard, pointer, or compositor\n' >&2
  exit 2
fi
if [[ "$PROFILE_SEEK_CARET_INPUT" != widget &&
      "$PROFILE_SEEK_CARET_INPUT" != compositor ]]; then
  printf 'error: text-area pointer input must be widget or compositor\n' >&2
  exit 2
fi
if [[ "$PROFILE_KEY_INPUT" != none && "$PROFILE_KEY_INPUT" != compositor ]]; then
  printf 'error: long-line key input must be none or compositor\n' >&2
  exit 2
fi
if [[ "$PROFILE_KEY_INPUT" == compositor &&
      "$EDITOR_LAUNCHER" == "$EDITOR" ]]; then
  printf 'error: compositor key input requires the compositor-key profile launcher\n' >&2
  exit 2
fi
if [[ "$PROFILE_SEEK" != 1 && "$PROFILE_SEEK_INPUT" != keyboard ]]; then
  printf 'error: slider seek input can be selected only when slider seeking is enabled\n' >&2
  exit 2
fi
if [[ "$PROFILE_SEEK_CARET_INPUT" == compositor &&
      ( "$PROFILE_SEEK" != 1 ||
        ( "$PROFILE_SEEK_INPUT" != pointer &&
          "$PROFILE_SEEK_INPUT" != compositor ) ) ]]; then
  printf 'error: compositor text-area input requires pointer slider seeking\n' >&2
  exit 2
fi
if [[ "$PROFILE_SEEK_INPUT" == compositor &&
      "$PROFILE_SEEK_CARET_INPUT" != compositor ]]; then
  printf 'error: compositor slider seeking also requires compositor text-area input\n' >&2
  exit 2
fi
if [[ "$PROFILE_SEEK_CARET_INPUT" == compositor &&
      "$EDITOR_LAUNCHER" == "$EDITOR" ]]; then
  printf 'error: compositor pointer input requires setting PLAINROOT_EDITOR_PROFILE_LAUNCHER to the compositor-pointer driver\n' >&2
  exit 2
fi
if [[ "$PROFILE_POINTER_DRAG" == 1 &&
      ( "$PROFILE_SEEK" != 1 ||
        ( "$PROFILE_SEEK_INPUT" != pointer &&
          "$PROFILE_SEEK_INPUT" != compositor ) ||
        "$PROFILE_SEEK_CARET_INPUT" != compositor ) ]]; then
  printf 'error: pointer drag profiling requires pointer slider seeking and compositor text-area input\n' >&2
  exit 2
fi
if [[ "$UNICODE_STRESS" == 1 && "$PROFILE_MIXED_SCRIPT" != 1 ]]; then
  printf 'error: Unicode stress coverage requires a mixed-script fixture\n' >&2
  exit 2
fi
if [[ "$REQUIRE_SOURCE_BIDI" == 1 && "$PROFILE_MIXED_SCRIPT" != 1 ]]; then
  printf 'error: source-bidi validation requires a mixed-script fixture\n' >&2
  exit 2
fi
if [[ "$SOURCE_BIDI_DURING_INDEX" == 1 &&
      ( "$REQUIRE_SOURCE_BIDI" != 1 || "$REQUIRE_EARLY_INDEX" != 1 ) ]]; then
  printf 'error: source-bidi-during-index profiling requires source-bidi and early-index validation\n' >&2
  exit 2
fi
if [[ "$REQUIRE_SOURCE_BIDI" == 1 && "$REQUIRE_EARLY_INDEX" == 1 &&
      "$SOURCE_BIDI_DURING_INDEX" != 1 ]]; then
  printf 'error: combine source-bidi and early-index validation only with source-bidi-during-index profiling\n' >&2
  exit 2
fi
if [[ "$POST_EDIT_SOURCE_BIDI" == 1 &&
      ( "$REQUIRE_SOURCE_BIDI" != 1 || "$PROFILE_SEEK" != 1 ) ]]; then
  printf 'error: post-edit source-bidi validation requires source-bidi validation and slider seeking\n' >&2
  exit 2
fi
if ! awk -v interval="$SAMPLE_INTERVAL_MS" \
    'BEGIN { exit (interval > 0 ? 0 : 1) }'; then
  printf 'error: memory sampling interval must be positive\n' >&2
  exit 2
fi
if ((PROFILE_RUNS > 100 || PROFILE_MIB > 4096)); then
  printf 'error: profile runs must be <= 100 and fixture size <= 4096 MiB\n' >&2
  exit 2
fi
if ((PROFILE_MIB < 8)); then
  printf 'error: line-window profile fixture must be at least 8 MiB to enter large-document mode\n' >&2
  exit 2
fi

mkdir -p -- "$FIXTURE_DIR"
python3 - "$FIXTURE" "$PROFILE_MIB" "$PROFILE_MIXED_SCRIPT" \
    "$UNICODE_STRESS" "$EDITABLE_WINDOW_BYTES" \
    "$SOURCE_BIDI_DURING_INDEX" <<'PY' | tee -- "$PROFILE_DIR/fixture-profile.txt"
import sys
from pathlib import Path

path = Path(sys.argv[1])
remaining = int(sys.argv[2]) * 1024 * 1024
mixed_script = sys.argv[3] == "1"
unicode_stress = sys.argv[4] == "1"
editable_window_bytes = int(sys.argv[5])
source_bidi_during_index = sys.argv[6] == "1"
source_bidi_tail_bytes = 16 * 1024 * 1024 if source_bidi_during_index else 0
pattern = b""
boundary_offset = 0
boundary_splits_arabic = False
boundary_splits_combining_cluster = False
if mixed_script:
    latin_prefix = b"abc "
    if unicode_stress:
        arabic_word = "مُحَمَّد".encode("utf-8")
        arabic_mark = "ُ".encode("utf-8")
        arabic_first_letter = "م".encode("utf-8")
        pattern = (
            latin_prefix
            + arabic_word
            + b" ffi\t"
            + "שָׁלוֹם".encode("utf-8")
            + b" "
            + "👩🏽‍💻".encode("utf-8")
            + b" 123"
        )
        pattern += b" " * (62 - len(pattern))
    else:
        arabic_word = "مرحبا".encode("utf-8")
        pattern = latin_prefix + arabic_word + b" xyz 123"
        pattern += b" " * (59 - len(pattern))
        arabic_first_letter = arabic_word[:2]
    cluster_edge_offset = len(latin_prefix) + len(arabic_first_letter)
    pattern_period = next(
        (
            candidate
            for candidate in range(len(pattern), 4097)
            if (editable_window_bytes - cluster_edge_offset) % candidate == 0
        ),
        None,
    )
    if pattern_period is None:
        raise RuntimeError(
            "could not align the editable-window edge with an Arabic cluster"
        )
    pattern = pattern * (pattern_period // len(pattern))
    pattern += b" " * (pattern_period - len(pattern))
    boundary_offset = editable_window_bytes % len(pattern)
    boundary_splits_arabic = (
        len(latin_prefix) < boundary_offset < len(latin_prefix) + len(arabic_word)
    )
    if not boundary_splits_arabic:
        raise RuntimeError("the first editable-window edge must split the Arabic word")
    if unicode_stress:
        arabic_mark_start = arabic_word.find(arabic_mark)
        boundary_splits_combining_cluster = (
            boundary_offset - len(latin_prefix)
            == arabic_mark_start
            == len(arabic_first_letter)
        )
        if not boundary_splits_combining_cluster:
            raise RuntimeError(
                "the first editable-window edge must split an Arabic base/mark cluster"
            )
    block = pattern * ((1024 * 1024) // len(pattern))
else:
    block = b"x" * (1024 * 1024)
with path.open("wb") as output:
    output.write(b"before\n")
    while remaining >= len(block):
        output.write(block)
        remaining -= len(block)
    if remaining:
        tail = block[:remaining]
        if unicode_stress:
            for trim in range(4):
                candidate = tail[: len(tail) - trim] if trim else tail
                try:
                    candidate.decode("utf-8")
                    tail = candidate + b" " * trim
                    break
                except UnicodeDecodeError:
                    continue
            else:
                raise RuntimeError("could not end the Unicode fixture on a UTF-8 boundary")
        output.write(tail)
    output.write(b"\nafter\nlast")
    if source_bidi_tail_bytes:
        output.write(b"\n")
        row = b"x" * 63 + b"\n"
        for _ in range(source_bidi_tail_bytes // len(row)):
            output.write(row)
print(
    f"fixture={path} bytes={path.stat().st_size} "
    f"source_bidi_tail_bytes={source_bidi_tail_bytes} "
    f"editable_window_bytes={editable_window_bytes} "
    f"mixed_script={int(mixed_script)} "
    f"unicode_stress={int(unicode_stress)} "
    f"pattern_bytes={len(pattern)} "
    f"window_boundary_offset={boundary_offset} "
    f"boundary_splits_arabic={int(boundary_splits_arabic)} "
    f"boundary_splits_combining_cluster={int(boundary_splits_combining_cluster)}"
)
PY
mkdir -p -- "$LOG_DIR"
memory_samples="$PROFILE_DIR/save-memory-samples.tsv"
process_memory_samples="$PROFILE_DIR/lifetime-memory-samples.tsv"
process_memory_summary="$PROFILE_DIR/lifetime-memory-summary.tsv"
printf '%s\n' \
  $'run\tstage\tsamples\tinterval_ms\tprivate_start_kib\tprivate_peak_kib\tprivate_end_kib\tprivate_peak_delta_kib\tvmhwm_start_kib\tvmhwm_peak_kib\tvmhwm_end_kib' \
  > "$memory_samples"
printf '%s\n' \
  $'run\tmonotonic_ns\telapsed_ms\trss_kib\tpss_kib\tprivate_kib\tvmhwm_kib' \
  > "$process_memory_samples"
printf '%s\n' \
  $'run\tsamples\tinterval_ms\tduration_ms\trss_peak_kib\tpss_peak_kib\tprivate_peak_kib\tvmhwm_peak_kib' \
  > "$process_memory_summary"

pointer_server_pid=''
pointer_server_socket=''
cleanup_pointer_server() {
  if [[ -n "$pointer_server_pid" ]] && kill -0 "$pointer_server_pid" 2>/dev/null; then
    kill -TERM "$pointer_server_pid" 2>/dev/null || true
    wait "$pointer_server_pid" 2>/dev/null || true
  fi
  if [[ -n "$pointer_server_socket" ]]; then
    rm -f -- "$pointer_server_socket"
  fi
}
if [[ "$PROFILE_SEEK_CARET_INPUT" == compositor ]]; then
  pointer_helper="${PLAINROOT_EDITOR_VIRTUAL_POINTER_HELPER:-$BUILD_ROOT/plainroot-editor/plainroot-editor-virtual-pointer}"
  if [[ "$pointer_helper" != /* ]]; then
    pointer_helper="$WORKSPACE_ROOT/$pointer_helper"
  fi
  if [[ ! -x "$pointer_helper" || -z "${XDG_RUNTIME_DIR:-}" ||
        -z "${PLAINROOT_DEBUG_SESSION_RUNTIME_DIR:-}" ||
        "$XDG_RUNTIME_DIR" != "$PLAINROOT_DEBUG_SESSION_RUNTIME_DIR" ]]; then
    printf 'error: compositor pointer profiling requires its helper inside the isolated debug session\n' >&2
    exit 2
  fi
  pointer_server_socket="$XDG_RUNTIME_DIR/plainroot-editor-pointer.sock"
  pointer_server_log="$LOG_DIR/virtual-pointer-server.log"
  "$pointer_helper" --serve "$pointer_server_socket" >"$pointer_server_log" 2>&1 &
  pointer_server_pid=$!
  trap cleanup_pointer_server EXIT
  pointer_server_ready=0
  for ((attempt = 0; attempt < 100; ++attempt)); do
    if rg -q -F 'virtual pointer server ready:' "$pointer_server_log" &&
        [[ -S "$pointer_server_socket" ]]; then
      pointer_server_ready=1
      break
    fi
    if ! kill -0 "$pointer_server_pid" 2>/dev/null; then
      cat -- "$pointer_server_log" >&2
      printf 'error: compositor pointer server exited during startup\n' >&2
      exit 1
    fi
    sleep 0.05
  done
  if ((pointer_server_ready == 0)); then
    cat -- "$pointer_server_log" >&2
    printf 'error: timed out waiting for the persistent compositor pointer\n' >&2
    exit 1
  fi
fi

for ((run = 1; run <= PROFILE_RUNS; ++run)); do
  log_file="$LOG_DIR/run-$run.log"
  working_file="$LOG_DIR/document-$run.txt"
  save_as_target="$working_file.save-as-target"
  run_memory="$LOG_DIR/run-$run.memory.tsv"
  run_process_memory="$LOG_DIR/run-$run.process-memory.tsv"
  profile_editor_pid_file="$LOG_DIR/run-$run.editor-pid"
  rm -f -- "$profile_editor_pid_file"
  # Each run uses a private path; the atomic save replaces that path rather
  # than modifying the shared fixture, so link its immutable blocks when the
  # filesystem allows it and avoid another full-size copy.
  if ! ln -- "$FIXTURE" "$working_file" 2>/dev/null; then
    cp -- "$FIXTURE" "$working_file"
  fi
  printf 'external save target\n' >"$save_as_target"
  env PLAINROOT_EDITOR_LARGE_DOCUMENTS=1 \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1 \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_PRESENTATIONS="$REQUIRE_PRESENTATIONS" \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS=1 \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_REQUIRE_SOURCE_BIDI="$REQUIRE_SOURCE_BIDI" \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_SOURCE_BIDI_DURING_INDEX="$SOURCE_BIDI_DURING_INDEX" \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_POST_EDIT_SOURCE_BIDI="$POST_EDIT_SOURCE_BIDI" \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_PRESENTATIONS="$REQUIRE_PRESENTATIONS" \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_WAIT_FOR_INDEX="$WAIT_FOR_INDEX" \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_SEEK="$PROFILE_SEEK" \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_SEEK_INPUT="$PROFILE_SEEK_INPUT" \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_SEEK_CARET_INPUT="$PROFILE_SEEK_CARET_INPUT" \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_POINTER_DRAG="${PROFILE_POINTER_DRAG}" \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_KEY_INPUT="$PROFILE_KEY_INPUT" \
      PLAINROOT_EDITOR_VIRTUAL_POINTER_SOCKET="$pointer_server_socket" \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_MEMORY_BASELINE="$MEMORY_BASELINE" \
      PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN="$MEMORY_BASELINE" \
      PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN_MS=500 \
      PLAINROOT_EDITOR_PROFILE_TARGET_PID_FILE="$profile_editor_pid_file" \
      PLAINROOT_PROFILE_INPUT=1 \
      "$EDITOR_LAUNCHER" "$working_file" >"$log_file" 2>&1 &
  editor_pid=$!
  sampling_pid="$editor_pid"
  if [[ "$EDITOR_LAUNCHER" != "$EDITOR" ]]; then
    sampling_pid=''
    for ((attempt = 0; attempt < 100; ++attempt)); do
      if [[ -s "$profile_editor_pid_file" ]]; then
        IFS= read -r sampling_pid < "$profile_editor_pid_file" || true
        if [[ "$sampling_pid" =~ ^[1-9][0-9]*$ ]] &&
            kill -0 "$sampling_pid" 2>/dev/null; then
          break
        fi
        sampling_pid=''
      fi
      if ! kill -0 "$editor_pid" 2>/dev/null; then
        break
      fi
      sleep 0.05
    done
    if [[ ! "$sampling_pid" =~ ^[1-9][0-9]*$ ]] ||
        ! kill -0 "$sampling_pid" 2>/dev/null; then
      cat -- "$log_file" >&2
      kill -TERM "$editor_pid" 2>/dev/null || true
      wait "$editor_pid" 2>/dev/null || true
      printf 'error: profile launcher did not publish a live editor PID for run %u\n' \
        "$run" >&2
      exit 1
    fi
  fi
  python3 "$EDITOR_ROOT/scripts/sample-large-document-save-memory.py" \
    "$sampling_pid" "$log_file" "$run_memory" \
    --interval-ms "$SAMPLE_INTERVAL_MS" \
    --process-output "$run_process_memory" &
  sampler_pid=$!
  editor_status=0
  wait "$editor_pid" || editor_status=$?
  sampler_status=0
  wait "$sampler_pid" || sampler_status=$?
  rm -f -- "$profile_editor_pid_file"
  if ((editor_status != 0 || sampler_status != 0)); then
    cat -- "$log_file" >&2
    printf 'error: editor profile process %u failed (editor=%u sampler=%u)\n' \
      "$run" "$editor_status" "$sampler_status" >&2
    exit 1
  fi
  {
    while IFS= read -r memory_row; do
      printf '%s\t%s\n' "$run" "$memory_row"
    done < <(tail -n +2 "$run_memory")
  } >> "$memory_samples"
  {
    while IFS= read -r memory_row; do
      printf '%s\t%s\n' "$run" "$memory_row"
    done < <(tail -n +2 "$run_process_memory")
  } >> "$process_memory_samples"
  process_summary_row=$(tail -n 1 "${run_process_memory%.tsv}.summary.tsv")
  printf '%s\t%s\n' "$run" "$process_summary_row" \
    >> "$process_memory_summary"
  if ! rg -q -F \
      'op=line-window-key-profile success=1 edit=1 undo=1 redo=1 save=1 conflict=1 overwrite=1 enter_guard=1 shift_enter_guard=1 save_responsiveness=1' \
      "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: editor profile process %u did not complete\n' "$run" >&2
    exit 1
  fi
  insert_at=$(sed -n 's/.* insert_at=\([0-9][0-9]*\).*/\1/p' "$log_file" | tail -n 1)
  if [[ ! "$insert_at" =~ ^[0-9]+$ ]]; then
    cat -- "$log_file" >&2
    printf 'error: editor profile process %u did not report its insertion offset\n' \
      "$run" >&2
    exit 1
  fi
  if [[ "$REQUIRE_EARLY_INDEX" == 1 ]] && ! rg -q -F \
      'op=line-window-key-profile action=enter-request index_complete=0' \
      "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: profile process %u did not request the first window before indexing completed\n' \
      "$run" >&2
    exit 1
  fi
  if [[ "$REQUIRE_SOURCE_BIDI" == 1 ]]; then
    source_bidi_success='op=line-window-source-bidi success=1 index_complete=1'
    if [[ "$SOURCE_BIDI_DURING_INDEX" == 1 ]]; then
      source_bidi_success='op=line-window-source-bidi success=1 index_complete='
    fi
    if ! rg -q -F "$source_bidi_success" "$log_file"; then
      cat -- "$log_file" >&2
      printf 'error: profile process %u did not install source-resolved bidi runs in the editor UI\n' \
        "$run" >&2
      exit 1
    fi
  fi
  if [[ "$REQUIRE_SOURCE_BIDI" == 1 ]] && ! rg -q -F \
      'step=input-during-bidi success=1' "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: editor profile process %u did not process input during source-bidi refinement\n' \
      "$run" >&2
    exit 1
  fi
  if [[ "$SOURCE_BIDI_DURING_INDEX" == 1 ]] && ! rg -q \
      'step=input-during-bidi success=1 .*index_complete=0 .*source_bidi_pending=1' \
      "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: input was not processed while source-bidi refinement was pending and line indexing was incomplete\n' >&2
    exit 1
  fi
  if [[ "$SOURCE_BIDI_DURING_INDEX" == 1 ]] && ! rg -q \
      'op=source-bidi-boundary-refresh line=.* index_complete=0 .* queued=1' \
      "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: completed paragraph boundary did not trigger an exact viewport refresh during document indexing\n' >&2
    exit 1
  fi
  if [[ "$REQUIRE_SOURCE_BIDI" == 1 ]] && ! rg -q -F \
      'global_navigation=1' "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: profile process %u did not complete global bidi navigation for the visible window\n' \
      "$run" >&2
    exit 1
  fi
  if [[ "$REQUIRE_PRESENTATIONS" == 1 ]]; then
    presented_steps=(enter next-window previous-window)
    if [[ "$REQUIRE_SOURCE_BIDI" == 1 ]]; then
      presented_steps=(enter-provisional source-bidi-refined next-window previous-window)
    fi
    if [[ "$PROFILE_SEEK" == 1 ]]; then
      presented_steps+=(slider-seek)
      if [[ "$PROFILE_SEEK_INPUT" == pointer ||
            "$PROFILE_SEEK_INPUT" == compositor ]]; then
        presented_steps+=(pointer-caret)
      fi
    fi
    if [[ "$PROFILE_POINTER_DRAG" == 1 ]]; then
      presented_steps+=(pointer-drag)
    fi
    for step in "${presented_steps[@]}"; do
      if ! rg -q -F "op=line-window-presented step=$step " "$log_file"; then
        cat -- "$log_file" >&2
        printf 'error: editor profile process %u did not present the %s long-line window\n' \
          "$run" "$step" >&2
        exit 1
      fi
    done
  fi
  if [[ "$WAIT_FOR_INDEX" == 1 ]] && ! rg -q -F \
      'step=index-after-edit success=1' "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: editor profile process %u did not complete indexing after edits and saves\n' \
      "$run" >&2
    exit 1
  fi
  if [[ "$PROFILE_SEEK" == 1 ]] && ! rg -q -F \
      "op=line-window-key-profile success=1 edit=1 undo=1 redo=1 save=1 conflict=1 overwrite=1 enter_guard=1 shift_enter_guard=1 save_responsiveness=1 index_complete_after_edit=1 line_seek=1 line_seek_input=$PROFILE_SEEK_INPUT" \
      "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: editor profile process %u did not complete the slider seek\n' \
      "$run" >&2
    exit 1
  fi
  if [[ "$POST_EDIT_SOURCE_BIDI" == 1 ]] && ! rg -q -F \
      'step=post-edit-source-bidi-ready success=1 ' "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: editor profile process %u did not refine the post-edit source-bidi window\n' \
      "$run" >&2
    exit 1
  fi
  if [[ "$PROFILE_SEEK" == 1 ]] && ! rg -q -F \
      "op=line-window-key-profile step=slider-seek success=1 input=$PROFILE_SEEK_INPUT " \
      "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: editor profile process %u did not verify the %s slider seek\n' \
      "$run" "$PROFILE_SEEK_INPUT" >&2
    exit 1
  fi
  if [[ "$PROFILE_SEEK" == 1 &&
        ( "$PROFILE_SEEK_INPUT" == pointer ||
          "$PROFILE_SEEK_INPUT" == compositor ) ]]; then
    caret_input=ui-synthetic-pointer
    if [[ "$PROFILE_SEEK_CARET_INPUT" == compositor ]]; then
      caret_input=compositor-virtual-pointer
    fi
    if ! rg -q -F \
        "op=line-window-key-profile step=pointer-caret success=1 input=$caret_input " \
        "$log_file"; then
      cat -- "$log_file" >&2
      printf 'error: editor profile process %u did not map the %s text-area pointer click into the remote long-line window\n' \
        "$run" "$caret_input" >&2
      exit 1
    fi
  fi
  if [[ "$PROFILE_POINTER_DRAG" == 1 ]] && ! rg -q -F \
      'op=line-window-pointer-drag success=1 input=compositor-virtual-pointer ' \
      "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: editor profile process %u did not extend selection across a line-window boundary using compositor pointer input\n' \
      "$run" >&2
    exit 1
  fi
  if [[ "$PROFILE_SEEK" == 1 && "$WAIT_FOR_INDEX" != 1 ]] && ! rg -q -F \
      'step=index-after-edit success=1' "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: slider profile process %u did not finish indexing before seeking\n' \
      "$run" >&2
    exit 1
  fi
  if ! python3 - "$FIXTURE" "$working_file" "$insert_at" "$POST_EDIT_SOURCE_BIDI" <<'PY'
import sys
from pathlib import Path

source_path, saved_path = map(Path, sys.argv[1:3])
insert_at = int(sys.argv[3])
replace_in_place = sys.argv[4] == "1"
saved_files = (saved_path, Path(str(saved_path) + ".save-as-target"))

def matches_edited_source(target_path: Path) -> bool:
    with source_path.open("rb") as source, target_path.open("rb") as target:
        remaining = insert_at
        while remaining:
            expected = source.read(min(64 * 1024, remaining))
            if not expected or target.read(len(expected)) != expected:
                return False
            remaining -= len(expected)
        if replace_in_place:
            if source.read(1) != b" ":
                return False
        if target.read(1) != b"z":
            return False
        while True:
            expected = source.read(64 * 1024)
            if not expected:
                return target.read(1) == b""
            if target.read(len(expected)) != expected:
                return False

for saved_file in saved_files:
    if not matches_edited_source(saved_file):
        print(
            f"error: saved file mismatch: path={saved_file} "
            f"source={source_path.stat().st_size} "
            f"saved={saved_file.stat().st_size} insert_at={insert_at}",
            file=sys.stderr,
        )
        sys.exit(1)
PY
  then
    printf 'error: saved bytes for profile process %u do not match\n' "$run" >&2
    exit 1
  fi
  rm -- "$working_file"
  rm -- "$save_as_target"
done

python3 - "$LOG_DIR" "$FIXTURE" "$PROFILE_RUNS" "$memory_samples" \
    "$EDITOR" "$process_memory_samples" "$process_memory_summary" \
    "$REQUIRE_SOURCE_BIDI" "$WAIT_FOR_INDEX" "$MEMORY_BASELINE" \
    "$REQUIRE_PRESENTATIONS" "$PROFILE_SEEK" "$PROFILE_MIXED_SCRIPT" \
    "$UNICODE_STRESS" "$EDITABLE_WINDOW_BYTES" "$REQUIRE_EARLY_INDEX" \
    "$PROFILE_SEEK_INPUT" "$PROFILE_SEEK_CARET_INPUT" \
    "$POST_EDIT_SOURCE_BIDI" "$PROFILE_POINTER_DRAG" \
    "$SOURCE_BIDI_DURING_INDEX" <<'PY'
import csv
import re
import sys
from pathlib import Path

log_dir = Path(sys.argv[1])
fixture = Path(sys.argv[2])
run_count = int(sys.argv[3])
memory_path = Path(sys.argv[4])
process_memory_path = Path(sys.argv[6])
process_memory_summary_path = Path(sys.argv[7])
require_source_bidi = sys.argv[8] == "1"
wait_for_index = sys.argv[9] == "1"
require_memory_baseline = sys.argv[10] == "1"
require_presentations = sys.argv[11] == "1"
profile_seek = sys.argv[12] == "1"
profile_mixed_script = sys.argv[13] == "1"
unicode_stress = sys.argv[14] == "1"
editable_window_bytes = int(sys.argv[15])
require_early_index = sys.argv[16] == "1"
profile_seek_input = sys.argv[17]
profile_seek_caret_input = sys.argv[18]
post_edit_source_bidi = sys.argv[19] == "1"
profile_pointer_drag = sys.argv[20] == "1"
source_bidi_during_index = sys.argv[21] == "1"
step_names = [
    "enter",
    "next-window",
    "previous-window",
    "edit",
    "undo",
    "redo",
    "save",
    "save-conflict",
    "save-overwrite",
]
if require_source_bidi:
    step_names.append("window-visible")
    step_names.append("input-during-bidi")
if wait_for_index:
    step_names.append("index-after-edit")
if profile_seek:
    if "index-after-edit" not in step_names:
        step_names.append("index-after-edit")
    step_names.append("slider-seek")
    if post_edit_source_bidi:
        step_names.append("post-edit-source-bidi-ready")
    if profile_seek_input in ("pointer", "compositor"):
        step_names.append("pointer-caret")
if profile_pointer_drag:
    step_names.append("pointer-drag")
steps = {
    name: [] for name in step_names
}
gate_failures = []
edit_viewport_sync = []
presentation_step_names = ["enter", "next-window", "previous-window"]
if require_source_bidi:
    presentation_step_names = [
        "enter-provisional",
        "source-bidi-refined",
        "next-window",
        "previous-window",
    ]
if profile_seek:
    presentation_step_names.append("slider-seek")
    if profile_seek_input in ("pointer", "compositor"):
        presentation_step_names.append("pointer-caret")
if profile_pointer_drag:
    presentation_step_names.append("pointer-drag")
if post_edit_source_bidi and require_presentations:
    presentation_step_names.append("post-edit-source-bidi-refined")
presented_steps = {name: [] for name in presentation_step_names}
pattern = re.compile(
    r"step=(enter|next-window|previous-window|edit|undo|redo|save-conflict|save-overwrite|save|window-visible|input-during-bidi|index-after-edit|slider-seek|post-edit-source-bidi-ready|pointer-caret) "
    r"success=1 (?:input=[a-z-]+ )?elapsed_ms=([0-9.]+) text_bytes=[0-9]+"
)
for run in range(1, run_count + 1):
    log_path = log_dir / f"run-{run}.log"
    log_text = log_path.read_text()
    post_edit_ready_seen = False
    for step, duration in pattern.findall(log_text):
        # The state-machine completion pass can report this readiness marker
        # again after the presentation wait. Measure the first transition once.
        if step == "post-edit-source-bidi-ready":
            if post_edit_ready_seen:
                continue
            post_edit_ready_seen = True
        steps[step].append(float(duration))
    if profile_pointer_drag:
        drag_match = re.search(
            r"op=line-window-pointer-drag success=1 "
            r"input=compositor-virtual-pointer elapsed_ms=([0-9.]+)",
            log_text,
        )
        if drag_match is None:
            print(f"error: run={run} has no completed compositor pointer drag", file=sys.stderr)
            sys.exit(1)
        steps["pointer-drag"].append(float(drag_match.group(1)))
    edit_sync_matches = re.findall(
        r"op=edit-to-viewport-sync-completion elapsed_ms=([0-9.]+)",
        log_text,
    )
    if len(edit_sync_matches) != 1:
        print(
            f"error: run={run} expected one edit-to-viewport-sync sample; "
            f"actual={len(edit_sync_matches)}",
            file=sys.stderr,
        )
        sys.exit(1)
    edit_viewport_sync.append(float(edit_sync_matches[0]))
    for step, duration in re.findall(
        r"op=line-window-presented "
        r"step=(enter|enter-provisional|source-bidi-refined|next-window|previous-window|slider-seek|post-edit-source-bidi-refined|pointer-caret|pointer-drag) "
        r"latency_ms=([0-9.]+)",
        log_text,
    ):
        presented_steps[step].append(float(duration))

print(
    f"profile=large-line-window runs={run_count} "
        f"fixture_bytes={fixture.stat().st_size} "
        f"editable_window_bytes={editable_window_bytes} "
    f"exact_saved_byte_checks={run_count * 2} slider_seek={int(profile_seek)} "
    f"slider_seek_input={profile_seek_input} "
    f"source_bidi_during_index={int(source_bidi_during_index)} "
    f"post_edit_source_bidi={int(post_edit_source_bidi)} "
    f"text_area_pointer_input={profile_seek_caret_input} "
    f"pointer_drag={int(profile_pointer_drag)} "
    f"mixed_script={int(profile_mixed_script)} "
    f"unicode_stress={int(unicode_stress)} "
    f"editor_binary={sys.argv[5]}"
)
early_requests = sum(
    "op=line-window-key-profile action=enter-request index_complete=0" in
    (log_dir / f"run-{run}.log").read_text()
    for run in range(1, run_count + 1)
)
print(
    f"first_window_requests_during_indexing={early_requests}/{run_count}"
)
if require_presentations:
    for step, values in presented_steps.items():
        values.sort()
        if len(values) != run_count:
            print(
                f"error: presented {step} samples expected={run_count} "
                f"actual={len(values)}",
                file=sys.stderr,
            )
            sys.exit(1)

        def presented_percentile(percentile: int) -> float:
            index = max(0, (len(values) * percentile + 99) // 100 - 1)
            return values[index]

        if step == "source-bidi-refined":
            metric = "source_bidi_refinement_sync_to_presented"
        elif step == "slider-seek" and profile_seek_input == "compositor":
            metric = "compositor_slider_seek_to_presented"
        elif step == "pointer-caret" and profile_seek_caret_input == "compositor":
            metric = "compositor_pointer_action_to_presented"
        elif step == "pointer-drag" and profile_pointer_drag:
            metric = "compositor_pointer_drag_to_presented"
        else:
            metric = f"synthetic_action_to_presented_{step}"
        print(
            f"{metric}_ms samples={len(values)} "
            f"p50={presented_percentile(50):.3f} "
            f"p95={presented_percentile(95):.3f} "
            f"p99={presented_percentile(99):.3f} max={values[-1]:.3f}"
        )
        if step in (
            "next-window",
            "previous-window",
            "slider-seek",
            "pointer-caret",
            "pointer-drag",
        ):
            if (presented_percentile(95) > 50.0 or
                    presented_percentile(99) > 66.7):
                action = (
                    "compositor slider seek"
                    if step == "slider-seek" and profile_seek_input == "compositor"
                    else "compositor pointer-caret"
                    if step == "pointer-caret" and profile_seek_caret_input == "compositor"
                    else step
                )
                gate_failures.append(
                    f"{action} action-to-presented-frame exceeded "
                    "50/66.7 ms p95/p99")
        elif (
            step == "enter"
            and require_early_index
            and presented_percentile(95) > 100.0
        ):
            gate_failures.append(
                "first editable window during indexing exceeded 100 ms p95")
        elif step == "enter-provisional" and presented_percentile(95) > 100.0:
            gate_failures.append(
                "first editable long-line viewport exceeded 100 ms p95")
if require_source_bidi:
    visual_index_pattern = re.compile(
        r"op=source-bidi-visual-index line=\d+ status=(\d+) "
        r"slices=(\d+) runs=(\d+) bytes_scanned=(\d+) bytes_read=(\d+) "
        r"capacity_bytes=(\d+) limit_bytes=(\d+) "
        r"index_wall_ms=([0-9.]+) index_cpu_ms=([0-9.]+) "
        r"queue_wait_ms=([0-9.]+) max_slice_wall_ms=([0-9.]+) "
        r"max_slice_cpu_ms=([0-9.]+) max_queue_wait_ms=([0-9.]+) "
        r"request_age_ms=([0-9.]+) unaccounted_ms=([0-9.]+)"
    )
    metric_names = (
        "status", "slices", "runs", "bytes_scanned", "bytes_read",
        "capacity_bytes", "limit_bytes", "index_wall_ms", "index_cpu_ms",
        "queue_wait_ms", "max_slice_wall_ms", "max_slice_cpu_ms",
        "max_queue_wait_ms", "request_age_ms", "unaccounted_ms",
    )
    visual_index_rows = []
    for run in range(1, run_count + 1):
        log_text = (log_dir / f"run-{run}.log").read_text()
        matches = visual_index_pattern.findall(log_text)
        if len(matches) != 1 or matches[0][0] != "2":
            print(
                f"error: run={run} expected one completed global visual-index profile; "
                f"actual={len(matches)} status="
                f"{matches[0][0] if matches else 'missing'}",
                file=sys.stderr,
            )
            sys.exit(1)
        row = dict(zip(metric_names, matches[0]))
        visual_index_rows.append(row)
    for field in metric_names[1:]:
        convert = float if field.endswith("_ms") else int
        values = sorted(convert(row[field]) for row in visual_index_rows)

        def visual_index_percentile(percentile: int) -> float:
            index = max(0, (len(values) * percentile + 99) // 100 - 1)
            return values[index]

        print(
            f"source_bidi_visual_index_{field} samples={len(values)} "
            f"p50={visual_index_percentile(50):.3f} "
            f"p95={visual_index_percentile(95):.3f} "
            f"p99={visual_index_percentile(99):.3f} max={values[-1]:.3f}"
        )
with process_memory_summary_path.open(newline="") as stream:
    process_summaries = list(csv.DictReader(stream, delimiter="\t"))
if len(process_summaries) != run_count:
    print(
        f"error: process memory summaries expected={run_count} "
        f"actual={len(process_summaries)} file={process_memory_summary_path}",
        file=sys.stderr,
    )
    sys.exit(1)
for field in (
    "duration_ms", "rss_peak_kib", "pss_peak_kib", "private_peak_kib",
    "vmhwm_peak_kib",
):
    values = sorted(float(row[field]) for row in process_summaries)

    def process_percentile(percentile: int) -> float:
        index = max(0, (len(values) * percentile + 99) // 100 - 1)
        return values[index]

    print(
        f"full_process_sampled_{field} runs={len(values)} "
        f"p50={process_percentile(50):.3f} "
        f"p95={process_percentile(95):.3f} "
        f"p99={process_percentile(99):.3f} max={values[-1]:.3f}"
    )
with process_memory_path.open(newline="") as stream:
    process_samples = list(csv.DictReader(stream, delimiter="\t"))
sample_counts = sorted(
    int(row["samples"]) for row in process_summaries
)
intervals = sorted(float(row["interval_ms"]) for row in process_summaries)
print(
    f"full_process_memory_sampling runs={run_count} "
    f"samples_per_run_min={sample_counts[0]} "
    f"samples_per_run_max={sample_counts[-1]} "
    f"interval_ms={intervals[0]:.3f} "
    f"raw_samples={len(process_samples)} "
    "scope=periodic_samples_may_miss_short_private_or_pss_peaks"
)
if require_memory_baseline:
    baseline_private = []
    for run in range(1, run_count + 1):
        log_text = (log_dir / f"run-{run}.log").read_text()
        match = re.search(
            r"op=process-memory stage=empty-editor-baseline "
            r"rss_kib=(\d+) pss_kib=(\d+) private_kib=(\d+) "
            r"vmhwm_kib=(\d+) success=1",
            log_text,
        )
        if match is None:
            print(
                f"error: run={run} has no valid empty-editor memory baseline",
                file=sys.stderr,
            )
            sys.exit(1)
        baseline_private.append(int(match.group(3)))
    peak_private = [int(row["private_peak_kib"]) for row in process_summaries]
    private_deltas = sorted(
        max(0, peak - baseline)
        for peak, baseline in zip(peak_private, baseline_private)
    )
    baseline_private.sort()

    def memory_percentile(values: list[int], percentile: int) -> int:
        index = max(0, (len(values) * percentile + 99) // 100 - 1)
        return values[index]

    print(
        f"empty_editor_private_baseline_kib runs={run_count} "
        f"p50={memory_percentile(baseline_private, 50)} "
        f"p95={memory_percentile(baseline_private, 95)} "
        f"max={baseline_private[-1]}"
    )
    print(
        f"per_document_private_peak_delta_kib runs={run_count} "
        f"p50={memory_percentile(private_deltas, 50)} "
        f"p95={memory_percentile(private_deltas, 95)} "
        f"max={private_deltas[-1]} target_kib=65536 "
        f"target_pass={int(private_deltas[-1] <= 65536)}"
    )
    if private_deltas[-1] > 65536:
        gate_failures.append(
            "additional per-document private memory exceeded 65536 KiB")
if wait_for_index or require_source_bidi or profile_seek:
    retained_stage = (
        "source-bidi-visual-index-complete"
        if require_source_bidi
        else "index-complete"
    )
    retained_fields = (
        "total_capacity_bytes",
        "sparse_index_capacity_bytes",
        "bidi_analysis_capacity_bytes",
        "bidi_visual_index_capacity_bytes",
        "inserted_text_capacity_bytes",
        "piece_descriptor_capacity_bytes",
        "history_capacity_bytes",
        "viewport_line_storage_capacity_bytes",
        "viewport_bidi_run_capacity_bytes",
        "viewport_bidi_navigation_capacity_bytes",
        "viewport_line_text_capacity_bytes",
        "viewport_shaping_context_capacity_bytes",
        "viewport_text_capacity_bytes",
        "pending_edit_text_capacity_bytes",
    )
    retained_rows = []
    for run in range(1, run_count + 1):
        log_text = (log_dir / f"run-{run}.log").read_text()
        matches = re.findall(
            rf"op=retained-memory stage={retained_stage} ([^\n]+)", log_text
        )
        if not matches:
            print(
                f"error: run={run} has no {retained_stage} retained-memory profile",
                file=sys.stderr,
            )
            sys.exit(1)
        snapshots = [
            dict(re.findall(r"([a-z_]+)=(\d+)", match))
            for match in matches
        ]
        complete_snapshots = [
            fields
            for fields in snapshots
            if all(name in fields for name in retained_fields)
        ]
        if not complete_snapshots:
            print(
                f"error: run={run} final retained-memory profile is incomplete",
                file=sys.stderr,
            )
            sys.exit(1)
        if len(matches) > 1:
            print(
                f"retained_memory_snapshots run={run} stage={retained_stage} "
                f"count={len(matches)} selected=last_complete"
            )
        fields = complete_snapshots[-1]
        retained_rows.append(
            {name: int(fields[name]) for name in retained_fields}
        )
    for field in retained_fields:
        values = sorted(row[field] for row in retained_rows)

        def retained_percentile(percentile: int) -> int:
            index = max(0, (len(values) * percentile + 99) // 100 - 1)
            return values[index]

        print(
            f"tracked_editor_capacity_bytes field={field} runs={len(values)} "
            f"p50={retained_percentile(50)} p95={retained_percentile(95)} "
            f"p99={retained_percentile(99)} max={values[-1]}"
        )
for step, durations in steps.items():
    if len(durations) != run_count:
        print(
            f"error: step={step} expected={run_count} actual={len(durations)} "
            f"logs={log_dir}",
            file=sys.stderr,
        )
        sys.exit(1)
    durations.sort()

    def nearest_rank(percentile: int) -> float:
        index = max(0, (len(durations) * percentile + 99) // 100 - 1)
        return durations[index]

    print(
        f"step={step} samples={run_count} p50_ms={nearest_rank(50):.3f} "
        f"p95_ms={nearest_rank(95):.3f} p99_ms={nearest_rank(99):.3f} "
        f"max_ms={durations[-1]:.3f}"
    )
    if step in ("next-window", "previous-window") and (
            nearest_rank(95) > 16.7 or nearest_rank(99) > 33.4):
        gate_failures.append(
            f"{step} model-to-viewport latency exceeded 16.7/33.4 ms p95/p99")
edit_viewport_sync.sort()

def edit_sync_percentile(percentile: int) -> float:
    index = max(0, (len(edit_viewport_sync) * percentile + 99) // 100 - 1)
    return edit_viewport_sync[index]

edit_sync_p95 = edit_sync_percentile(95)
edit_sync_p99 = edit_sync_percentile(99)
print(
    f"edit_request_to_viewport_sync samples={len(edit_viewport_sync)} "
    f"p50_ms={edit_sync_percentile(50):.3f} "
    f"p95_ms={edit_sync_p95:.3f} p99_ms={edit_sync_p99:.3f} "
    f"max_ms={edit_viewport_sync[-1]:.3f} "
    f"target_p95_ms=16.7 target_p99_ms=33.4 "
    f"target_pass={int(edit_sync_p95 <= 16.7 and edit_sync_p99 <= 33.4)}"
)
with memory_path.open(newline="") as stream:
    memory_rows = list(csv.DictReader(stream, delimiter="\t"))
for stage in ("same-path", "overwrite"):
    rows = [row for row in memory_rows if row["stage"] == stage]
    if len(rows) != run_count:
        print(
            f"error: save memory phase={stage} expected={run_count} "
            f"actual={len(rows)} file={memory_path}",
            file=sys.stderr,
        )
        sys.exit(1)
    deltas = sorted(int(row["private_peak_delta_kib"]) for row in rows)
    sample_counts = sorted(int(row["samples"]) for row in rows)

    def memory_percentile(percentile: int) -> int:
        index = max(0, (len(deltas) * percentile + 99) // 100 - 1)
        return deltas[index]

    print(
        f"save_private_sampled_peak stage={stage} samples={len(rows)} "
        f"p50_delta_kib={memory_percentile(50)} "
        f"p95_delta_kib={memory_percentile(95)} "
        f"p99_delta_kib={memory_percentile(99)} "
        f"max_samples_per_save={sample_counts[-1]} "
        f"interval_ms={rows[0]['interval_ms']}"
    )
responsiveness = []
for run in range(1, run_count + 1):
    log_text = (log_dir / f"run-{run}.log").read_text()
    entries = re.findall(
        r"op=save-event-loop-responsiveness[^\n]*samples_ms=([^ ]*) success=([01])",
        log_text,
    )
    if len(entries) != 1 or entries[0][1] != "1":
        print(
            f"error: run={run} missing or invalid save responsiveness profile",
            file=sys.stderr,
        )
        sys.exit(1)
    samples = [float(value) for value in entries[0][0].split(",") if value]
    if not samples:
        print(f"error: run={run} recorded no event-loop samples", file=sys.stderr)
        sys.exit(1)
    responsiveness.extend(samples)
responsiveness.sort()

def response_percentile(percentile: int) -> float:
    index = max(0, (len(responsiveness) * percentile + 99) // 100 - 1)
    return responsiveness[index]

response_p95 = response_percentile(95)
response_p99 = response_percentile(99)
response_max = responsiveness[-1]
target_pass = response_p95 <= 16.7 and response_p99 <= 33.4
print(
    f"save_event_loop_callback_latency samples={len(responsiveness)} "
    f"probe_interval_ms=5 p50_ms={response_percentile(50):.3f} "
    f"p95_ms={response_p95:.3f} p99_ms={response_p99:.3f} "
    f"max_ms={response_max:.3f} tentative_target_p95_ms=16.7 "
    f"tentative_target_p99_ms=33.4 target_pass={int(target_pass)}"
)
print(
    "measurement_scope=toolkit_application_post_callback_latency_under_a_"
    "5ms_probe_that_requests_ui_refresh; this_is_not_physical_input_to_"
    "present_latency"
)
print(f"per_run_logs={log_dir}")
print(f"save_memory_samples={memory_path}")
print(f"lifetime_memory_samples={process_memory_path}")
print(f"lifetime_memory_summary={process_memory_summary_path}")
if gate_failures:
    for failure in gate_failures:
        print(f"acceptance_gate_failed={failure}", file=sys.stderr)
    sys.exit(1)
if not target_pass:
    print("error: pooled save responsiveness exceeded the tentative target", file=sys.stderr)
    sys.exit(1)
PY
