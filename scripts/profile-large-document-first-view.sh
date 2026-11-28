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
RUNS="${2:-30}"
CACHE_MODE="${PLAINROOT_FIRST_VIEW_CACHE_MODE:-warm}"
OPEN_MODE="${PLAINROOT_FIRST_VIEW_OPEN_MODE:-deferred}"
DEFER_INITIAL_OPEN_MS="${PLAINROOT_FIRST_VIEW_DEFER_INITIAL_OPEN_MS:-500}"
PROFILE_DIR="${3:-$BUILD_ROOT/large-document-measurements/first-view-profile-$CACHE_MODE-$OPEN_MODE}"

if [[ -z "${HYPRLAND_INSTANCE_SIGNATURE:-}" ||
      -z "${PLAINROOT_DEBUG_SESSION_LOG:-}" ||
      -z "${XDG_RUNTIME_DIR:-}" ||
      "${XDG_RUNTIME_DIR##*/}" != d.* ]] ||
    ! command -v hyprctl >/dev/null 2>&1 ||
    [[ ! -S "${XDG_RUNTIME_DIR:-}/hypr/${HYPRLAND_INSTANCE_SIGNATURE:-}/.socket.sock" ]]; then
  printf 'error: run this profile as a consumer of its isolated just debug-session\n' >&2
  exit 2
fi

exit_profile_session() {
  hyprctl --instance "$HYPRLAND_INSTANCE_SIGNATURE" \
    eval "hl.dispatch(hl.dsp.exit())" >/dev/null 2>&1 || true
}
trap exit_profile_session EXIT

if (($# < 1 || $# > 3)); then
  printf 'Usage: %s FILE [RUNS [OUTPUT_DIR]]\n' "${0##*/}" >&2
  exit 2
fi
FIXTURE="$1"
if [[ "$FIXTURE" != /* ]]; then
  FIXTURE="$WORKSPACE_ROOT/$FIXTURE"
fi
if [[ ! -r "$FIXTURE" || ! -f "$FIXTURE" ]]; then
  printf 'error: readable regular-file fixture required: %s\n' "$FIXTURE" >&2
  exit 2
fi
if [[ ! -w "$FIXTURE" ]]; then
  printf 'error: writable fixture required for trustworthy fincore residency checks: %s\n' \
    "$FIXTURE" >&2
  exit 2
fi
if [[ ! "$RUNS" =~ ^[1-9][0-9]*$ ]] || ((RUNS > 100)); then
  printf 'error: RUNS must be an integer from 1 to 100\n' >&2
  exit 2
fi
if [[ "$CACHE_MODE" != "warm" && "$CACHE_MODE" != "cold" &&
      "$CACHE_MODE" != "alternating" ]]; then
  printf 'error: PLAINROOT_FIRST_VIEW_CACHE_MODE must be warm, cold, or alternating\n' >&2
  exit 2
fi
if [[ "$CACHE_MODE" == "alternating" ]] && ((RUNS % 2 != 0)); then
  printf 'error: alternating cache mode requires an even RUNS count\n' >&2
  exit 2
fi
if [[ "$OPEN_MODE" != "immediate" && "$OPEN_MODE" != "deferred" ]]; then
  printf 'error: PLAINROOT_FIRST_VIEW_OPEN_MODE must be immediate or deferred\n' >&2
  exit 2
fi
if [[ "$OPEN_MODE" == "deferred" ]] && \
    { [[ ! "$DEFER_INITIAL_OPEN_MS" =~ ^[0-9]{1,4}$ ]] || \
      ((10#$DEFER_INITIAL_OPEN_MS > 5000)); }; then
  printf 'error: PLAINROOT_FIRST_VIEW_DEFER_INITIAL_OPEN_MS must be from 0 to 5000\n' >&2
  exit 2
fi
if [[ ! -x "$EDITOR" ]]; then
  printf 'error: editor is not built: %s\n' "$EDITOR" >&2
  exit 2
fi
if ! command -v fincore >/dev/null 2>&1; then
  printf 'error: fincore is required to verify fixture page-cache state\n' >&2
  exit 2
fi
if [[ "$PROFILE_DIR" != /* ]]; then
  PROFILE_DIR="$WORKSPACE_ROOT/$PROFILE_DIR"
fi

mkdir -p -- "$PROFILE_DIR/runs"
plainroot_editor_prepare_profile_runtime "$EDITOR" "$WORKSPACE_ROOT" "$PROFILE_DIR"
SAMPLES="$PROFILE_DIR/samples.tsv"
printf 'run\tcache_mode\topen_mode\tresident_bytes_before_open\topen_to_presented_ms\tlaunch_to_presented_ms\tprocess_to_window_ready_ms\tprocess_to_open_request_ms\tready_to_open_request_ms\tprocess_to_first_window_frame_ms\tprocess_to_first_content_ms\topen_request_precedes_first_frame_submission\tsync_to_presented_ms\tfile_bytes\tfirst_line\teditor_binary\n' \
  > "$SAMPLES"
FILE_BYTES="$(stat -c '%s' -- "$FIXTURE")"
PAGE_SIZE="$(getconf PAGESIZE)"
EXPECTED_RESIDENT_BYTES=$(( (FILE_BYTES + PAGE_SIZE - 1) / PAGE_SIZE * PAGE_SIZE ))
printf 'Editor binary: %s\n' "$EDITOR"
printf 'Open mode: %s\n' "$OPEN_MODE"
if [[ "$OPEN_MODE" == "deferred" ]]; then
  printf 'Deferred-open delay: %s ms\n' "$DEFER_INITIAL_OPEN_MS"
fi

resident_bytes() {
  fincore --bytes --noheadings --output RES -- "$FIXTURE" |
    awk 'NF { print $1; found = 1 } END { if (!found) exit 1 }'
}

warm_fixture() {
  python3 - "$FIXTURE" <<'PY'
import sys
from pathlib import Path

with Path(sys.argv[1]).open("rb") as source:
    while source.read(4 * 1024 * 1024):
        pass
PY
}

evict_fixture() {
  python3 - "$FIXTURE" <<'PY'
import os
import sys

if not hasattr(os, "posix_fadvise"):
    raise SystemExit("posix_fadvise is unavailable")
fd = os.open(sys.argv[1], os.O_RDONLY)
try:
    os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
finally:
    os.close(fd)
PY
}

for ((run = 1; run <= RUNS; ++run)); do
  log_file="$PROFILE_DIR/runs/run-$run.log"
  sample_mode="$CACHE_MODE"
  if [[ "$CACHE_MODE" == "alternating" ]]; then
    pair_index=$(((run - 1) / 2))
    if ((run % 2 == 1)); then
      if ((pair_index % 2 == 0)); then sample_mode=warm; else sample_mode=cold; fi
    else
      if ((pair_index % 2 == 0)); then sample_mode=cold; else sample_mode=warm; fi
    fi
  fi
  if [[ "$sample_mode" == "cold" ]]; then
    resident_before_open="-1"
    for attempt in {1..5}; do
      evict_fixture
      resident_before_open="$(resident_bytes)"
      ((resident_before_open == 0)) && break
      sleep 0.05
    done
    if ((resident_before_open != 0)); then
      printf 'error: could not evict fixture pages before cold sample %s (resident=%s bytes)\n' \
        "$run" "$resident_before_open" >&2
      exit 1
    fi
  else
    resident_before_open="$(resident_bytes)"
    if ((resident_before_open < EXPECTED_RESIDENT_BYTES)); then
      warm_fixture
      resident_before_open="$(resident_bytes)"
    fi
    if ((resident_before_open < EXPECTED_RESIDENT_BYTES)); then
      printf 'error: warm fixture is not fully resident before sample %s (resident=%s expected_at_least=%s bytes)\n' \
        "$run" "$resident_before_open" "$EXPECTED_RESIDENT_BYTES" >&2
      exit 1
    fi
  fi
  editor_env=(
    PLAINROOT_EDITOR_LARGE_DOCUMENTS=1
    PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1
    PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_PRESENTATIONS=1
    PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_EXIT_AFTER_FIRST_VIEW=1
  )
  if [[ "$OPEN_MODE" == "deferred" ]]; then
    editor_env+=(PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN=1
      "PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN_MS=$DEFER_INITIAL_OPEN_MS")
  fi
  if ! startup_metrics="$(python3 - "$EDITOR" "$FIXTURE" \
      "$log_file" "${editor_env[@]}" <<'PY'
import os
import subprocess
import sys
import time
from pathlib import Path

editor, fixture, log_path, *settings = sys.argv[1:]
environment = os.environ.copy()
for setting in settings:
    name, value = setting.split("=", 1)
    environment[name] = value

started_ns = time.clock_gettime_ns(time.CLOCK_MONOTONIC)
process = subprocess.run(
    [editor, fixture], env=environment, stdout=subprocess.PIPE,
    stderr=subprocess.STDOUT, check=False,
)
Path(log_path).write_bytes(process.stdout)
if process.returncode != 0:
    raise SystemExit(process.returncode)

text = process.stdout.decode(errors="replace")
events = {}
for line in text.splitlines():
    if "plainroot-editor-large-profile" not in line:
        continue
    if "op=process-start " in line:
        events["process_start"] = int(line.split("monotonic_ns=", 1)[1].split()[0])
    elif "op=window-ready " in line:
        events["window_ready"] = int(line.split("monotonic_ns=", 1)[1].split()[0])
    elif "op=initial-open-request " in line:
        events["open_request"] = int(line.split("monotonic_ns=", 1)[1].split()[0])
    elif "op=first-window-frame-presented " in line:
        events["first_window_frame"] = int(
            line.split("presented_monotonic_ns=", 1)[1].split()[0])
    elif "op=first-view-presented " in line:
        events["first_content"] = int(
            line.split("presented_monotonic_ns=", 1)[1].split()[0])

required = ("process_start", "window_ready", "open_request",
            "first_window_frame", "first_content")
missing = [event for event in required if event not in events]
if missing:
    print("error: missing timestamped startup events: " + ", ".join(missing),
          file=sys.stderr)
    raise SystemExit(1)
if any(events[event] == 0 for event in required):
    raise SystemExit("error: startup event has an invalid monotonic timestamp")

process_start = events["process_start"]
frame_match = next(
    (line for line in text.splitlines()
     if "op=first-window-frame-presented " in line), None)
if frame_match is None:
    raise SystemExit("error: first window frame event is missing")
precedes = frame_match.split("open_request_precedes_frame_submission=", 1)[1].split()[0]
metrics_ns = (
    events["first_content"] - started_ns,
    events["window_ready"] - process_start,
    events["open_request"] - process_start,
    events["open_request"] - events["window_ready"],
    events["first_window_frame"] - process_start,
    events["first_content"] - process_start,
)
metrics_ms = [value / 1_000_000 for value in metrics_ns]
print("\t".join([*(f"{metric:.3f}" for metric in metrics_ms), precedes]))
PY
  )"; then
    cat -- "$log_file" >&2
    printf 'error: editor failed during first-view sample %s\n' "$run" >&2
    exit 1
  fi
  if ! python3 - "$log_file" "$run" "$sample_mode" \
      "$resident_before_open" "$EDITOR" "$OPEN_MODE" \
      "$startup_metrics" >> "$SAMPLES" <<'PY'
import re
import sys
from pathlib import Path

text = Path(sys.argv[1]).read_text(errors="replace")
match = re.search(
    r"op=first-view-presented open_to_presented_ms=([0-9.]+) "
    r"sync_to_presented_ms=([0-9.]+) presented_monotonic_ns=\d+ "
    r"line=(\d+) source_bytes=(\d+)",
    text,
)
if not match:
    print("error: log has no first presented viewport sample", file=sys.stderr)
    raise SystemExit(1)
open_ms, sync_ms, first_line, file_bytes = match.groups()
startup_metrics = sys.argv[7].split("\t")
frame = re.search(
    r"op=first-window-frame-presented frame_sequence=\d+ "
    r"open_request_precedes_frame_submission=(\d+)", text,
)
if len(startup_metrics) != 7 or not frame:
    print("error: incomplete startup presentation profile", file=sys.stderr)
    raise SystemExit(1)
print("\t".join((sys.argv[2], sys.argv[3], sys.argv[6], sys.argv[4],
                  open_ms, startup_metrics[0], startup_metrics[1],
                  startup_metrics[2], startup_metrics[3], startup_metrics[4],
                  startup_metrics[5], startup_metrics[6], sync_ms, file_bytes,
                  first_line, sys.argv[5])))
PY
  then
    cat -- "$log_file" >&2
    printf 'error: first-view sample %s did not complete\n' "$run" >&2
    exit 1
  fi
done

python3 - "$SAMPLES" <<'PY'
import csv
import math
import sys
from pathlib import Path

with Path(sys.argv[1]).open(newline="") as source:
    rows = list(csv.DictReader(source, delimiter="\t"))

def report(name: str) -> None:
    values = sorted(float(row[name]) for row in rows)
    def nearest_rank(percentile: int) -> float:
        return values[max(0, math.ceil(percentile * len(values) / 100) - 1)]
    print(
        f"{name}: n={len(values)} "
        f"p50={nearest_rank(50):.3f}ms "
        f"p95={nearest_rank(95):.3f}ms "
        f"p99={nearest_rank(99):.3f}ms "
        f"max={values[-1]:.3f}ms"
    )

if not rows:
    raise SystemExit("error: no first-view samples collected")
all_rows = rows
for open_mode in ("immediate", "deferred"):
    for mode in ("warm", "cold"):
        mode_rows = [row for row in all_rows
                     if row["open_mode"] == open_mode and row["cache_mode"] == mode]
        if not mode_rows:
            continue
        rows = mode_rows
        print(f"open_mode={open_mode} cache_mode={mode} samples={len(rows)} "
              f"resident_bytes_before_open={rows[0]['resident_bytes_before_open']} "
              f"file_bytes={rows[0]['file_bytes']} first_line={rows[0]['first_line']} "
              f"editor_binary={rows[0]['editor_binary']}")
        report("open_to_presented_ms")
        report("launch_to_presented_ms")
        report("process_to_window_ready_ms")
        report("process_to_open_request_ms")
        report("ready_to_open_request_ms")
        report("process_to_first_window_frame_ms")
        report("process_to_first_content_ms")
        report("sync_to_presented_ms")
PY

printf 'Raw samples: %s\n' "$SAMPLES"
printf 'Per-run logs: %s/runs\n' "$PROFILE_DIR"
