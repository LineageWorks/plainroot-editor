#!/usr/bin/env bash
set -Eeuo pipefail

EDITOR_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
WORKSPACE_ROOT="$(cd -- "$EDITOR_ROOT/.." && pwd -P)"
EDITOR="$WORKSPACE_ROOT/build/plainroot-editor/plainroot-editor"
RUNS="${2:-30}"
PROFILE_DIR="${3:-$WORKSPACE_ROOT/build/large-document-measurements/first-view-profile}"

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
if [[ ! "$RUNS" =~ ^[1-9][0-9]*$ ]] || ((RUNS > 100)); then
  printf 'error: RUNS must be an integer from 1 to 100\n' >&2
  exit 2
fi
if [[ ! -x "$EDITOR" ]]; then
  printf 'error: editor is not built: %s\n' "$EDITOR" >&2
  exit 2
fi
if [[ "$PROFILE_DIR" != /* ]]; then
  PROFILE_DIR="$WORKSPACE_ROOT/$PROFILE_DIR"
fi

mkdir -p -- "$PROFILE_DIR/runs"
SAMPLES="$PROFILE_DIR/samples.tsv"
printf 'run\topen_to_presented_ms\tsync_to_presented_ms\tfile_bytes\tfirst_line\n' \
  > "$SAMPLES"

for ((run = 1; run <= RUNS; ++run)); do
  log_file="$PROFILE_DIR/runs/run-$run.log"
  if ! env \
      PLAINROOT_EDITOR_LARGE_DOCUMENTS=1 \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1 \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_PRESENTATIONS=1 \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_EXIT_AFTER_FIRST_VIEW=1 \
      PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN=1 \
      "$EDITOR" "$FIXTURE" >"$log_file" 2>&1; then
    cat -- "$log_file" >&2
    printf 'error: editor failed during first-view sample %s\n' "$run" >&2
    exit 1
  fi
  if ! python3 - "$log_file" "$run" >> "$SAMPLES" <<'PY'
import re
import sys
from pathlib import Path

text = Path(sys.argv[1]).read_text(errors="replace")
match = re.search(
    r"op=first-view-presented open_to_presented_ms=([0-9.]+) "
    r"sync_to_presented_ms=([0-9.]+) line=(\d+) source_bytes=(\d+)",
    text,
)
if not match:
    print("error: log has no first presented viewport sample", file=sys.stderr)
    raise SystemExit(1)
open_ms, sync_ms, first_line, file_bytes = match.groups()
print("\t".join((sys.argv[2], open_ms, sync_ms, file_bytes, first_line)))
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
print(f"samples={len(rows)} file_bytes={rows[0]['file_bytes']} first_line={rows[0]['first_line']}")
report("open_to_presented_ms")
report("sync_to_presented_ms")
PY

printf 'Raw samples: %s\n' "$SAMPLES"
printf 'Per-run logs: %s/runs\n' "$PROFILE_DIR"
