#!/usr/bin/env bash
set -Eeuo pipefail

EDITOR_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
WORKSPACE_ROOT="$(cd -- "$EDITOR_ROOT/.." && pwd -P)"
BUILD_ROOT="$WORKSPACE_ROOT/build"
EDITOR="${PLAINROOT_EDITOR_BINARY:-$BUILD_ROOT/plainroot-editor/plainroot-editor}"
if [[ "$EDITOR" != /* ]]; then
  EDITOR="$WORKSPACE_ROOT/$EDITOR"
fi
PROFILE_DIR="${PLAINROOT_LINE_WINDOW_PROFILE_DIR:-$BUILD_ROOT/large-document-measurements/line-window-profile}"
PROFILE_RUNS="${PLAINROOT_LINE_WINDOW_PROFILE_RUNS:-30}"
PROFILE_MIB="${PLAINROOT_LINE_WINDOW_PROFILE_MIB:-16}"
SAMPLE_INTERVAL_MS="${PLAINROOT_LINE_WINDOW_SAVE_MEMORY_INTERVAL_MS:-25}"
REQUIRE_EARLY_INDEX="${PLAINROOT_LINE_WINDOW_REQUIRE_EARLY_INDEX:-0}"
EDITABLE_WINDOW_BYTES=6144
FIXTURE_DIR="$PROFILE_DIR/fixtures"
FIXTURE="$FIXTURE_DIR/oversized-single-line.txt"
LOG_DIR="$PROFILE_DIR/runs"

if [[ ! -x "$EDITOR" ]]; then
  printf 'error: editor is not built: %s\n' "$EDITOR" >&2
  exit 2
fi
if [[ ! "$PROFILE_RUNS" =~ ^[1-9][0-9]*$ ||
      ! "$PROFILE_MIB" =~ ^[1-9][0-9]*$ ||
      ! "$SAMPLE_INTERVAL_MS" =~ ^[0-9]+([.][0-9]+)?$ ||
      ! "$REQUIRE_EARLY_INDEX" =~ ^[01]$ ]]; then
  printf 'error: runs and fixture size must be positive integers; memory sampling interval must be numeric; early-index requirement must be 0 or 1\n' >&2
  exit 2
fi
if ((PROFILE_RUNS > 100 || PROFILE_MIB > 4096)); then
  printf 'error: profile runs must be <= 100 and fixture size <= 4096 MiB\n' >&2
  exit 2
fi

mkdir -p -- "$FIXTURE_DIR"
python3 - "$FIXTURE" "$PROFILE_MIB" <<'PY'
import sys
from pathlib import Path

path = Path(sys.argv[1])
remaining = int(sys.argv[2]) * 1024 * 1024
block = b"x" * (1024 * 1024)
with path.open("wb") as output:
    output.write(b"before\n")
    while remaining >= len(block):
        output.write(block)
        remaining -= len(block)
    if remaining:
        output.write(block[:remaining])
    output.write(b"\nafter\nlast")
print(f"fixture={path} bytes={path.stat().st_size}")
PY
mkdir -p -- "$LOG_DIR"
memory_samples="$PROFILE_DIR/save-memory-samples.tsv"
printf '%s\n' \
  $'run\tstage\tsamples\tinterval_ms\tprivate_start_kib\tprivate_peak_kib\tprivate_end_kib\tprivate_peak_delta_kib\tvmhwm_start_kib\tvmhwm_peak_kib\tvmhwm_end_kib' \
  > "$memory_samples"

for ((run = 1; run <= PROFILE_RUNS; ++run)); do
  log_file="$LOG_DIR/run-$run.log"
  working_file="$LOG_DIR/document-$run.txt"
  save_as_target="$working_file.save-as-target"
  run_memory="$LOG_DIR/run-$run.memory.tsv"
  insert_at=$((7 + EDITABLE_WINDOW_BYTES / 2 + 4))
  cp -- "$FIXTURE" "$working_file"
  printf 'external save target\n' >"$save_as_target"
  env PLAINROOT_EDITOR_LARGE_DOCUMENTS=1 \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1 \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS=1 \
      "$EDITOR" "$working_file" >"$log_file" 2>&1 &
  editor_pid=$!
  python3 "$EDITOR_ROOT/scripts/sample-large-document-save-memory.py" \
    "$editor_pid" "$log_file" "$run_memory" \
    --interval-ms "$SAMPLE_INTERVAL_MS" &
  sampler_pid=$!
  editor_status=0
  wait "$editor_pid" || editor_status=$?
  sampler_status=0
  wait "$sampler_pid" || sampler_status=$?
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
  if ! rg -q -F \
      'op=line-window-key-profile success=1 edit=1 undo=1 redo=1 save=1 conflict=1 overwrite=1 enter_guard=1 shift_enter_guard=1 save_responsiveness=1' \
      "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: editor profile process %u did not complete\n' "$run" >&2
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
  if ! python3 - "$FIXTURE" "$working_file" "$insert_at" <<'PY'
import sys
from pathlib import Path

source_path, saved_path = map(Path, sys.argv[1:3])
insert_at = int(sys.argv[3])
saved_files = (saved_path, Path(str(saved_path) + ".save-as-target"))

def matches_inserted_source(target_path: Path) -> bool:
    with source_path.open("rb") as source, target_path.open("rb") as target:
        remaining = insert_at
        while remaining:
            expected = source.read(min(64 * 1024, remaining))
            if not expected or target.read(len(expected)) != expected:
                return False
            remaining -= len(expected)
        if target.read(1) != b"z":
            return False
        while True:
            expected = source.read(64 * 1024)
            if not expected:
                return target.read(1) == b""
            if target.read(len(expected)) != expected:
                return False

for saved_file in saved_files:
    if not matches_inserted_source(saved_file):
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

python3 - "$LOG_DIR" "$FIXTURE" "$PROFILE_RUNS" "$memory_samples" "$EDITOR" <<'PY'
import csv
import re
import sys
from pathlib import Path

log_dir = Path(sys.argv[1])
fixture = Path(sys.argv[2])
run_count = int(sys.argv[3])
memory_path = Path(sys.argv[4])
steps = {
    name: []
    for name in (
        "enter",
        "right",
        "left",
        "edit",
        "undo",
        "redo",
        "save",
        "save-conflict",
        "save-overwrite",
    )
}
pattern = re.compile(
    r"step=(enter|right|left|edit|undo|redo|save-conflict|save-overwrite|save) "
    r"success=1 elapsed_ms=([0-9.]+) text_bytes=[0-9]+"
)
for run in range(1, run_count + 1):
    log_path = log_dir / f"run-{run}.log"
    log_text = log_path.read_text()
    for step, duration in pattern.findall(log_text):
        steps[step].append(float(duration))

print(
    f"profile=large-line-window runs={run_count} "
    f"fixture_bytes={fixture.stat().st_size} editable_window_bytes=6144 "
    f"exact_saved_byte_checks={run_count * 2} editor_binary={sys.argv[5]}"
)
early_requests = sum(
    "op=line-window-key-profile action=enter-request index_complete=0" in
    (log_dir / f"run-{run}.log").read_text()
    for run in range(1, run_count + 1)
)
print(
    f"first_window_requests_during_indexing={early_requests}/{run_count}"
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
    f"probe_interval_ms=250 p50_ms={response_percentile(50):.3f} "
    f"p95_ms={response_p95:.3f} p99_ms={response_p99:.3f} "
    f"max_ms={response_max:.3f} tentative_target_p95_ms=16.7 "
    f"tentative_target_p99_ms=33.4 target_pass={int(target_pass)}"
)
print(
    "measurement_scope=toolkit_application_post_callback_latency_under_a_"
    "250ms_probe_that_requests_ui_refresh; this_is_not_physical_input_to_"
    "present_latency"
)
print(f"per_run_logs={log_dir}")
print(f"save_memory_samples={memory_path}")
if not target_pass:
    print("error: pooled save responsiveness exceeded the tentative target", file=sys.stderr)
    sys.exit(1)
PY
