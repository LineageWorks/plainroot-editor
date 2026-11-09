#!/usr/bin/env bash
set -Eeuo pipefail

EDITOR_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
WORKSPACE_ROOT="$(cd -- "$EDITOR_ROOT/.." && pwd -P)"
BUILD_ROOT="$WORKSPACE_ROOT/build"
EDITOR="$BUILD_ROOT/plainroot-editor/plainroot-editor"
PROFILE_DIR="$BUILD_ROOT/large-document-measurements/line-window-profile"
FIXTURE_DIR="$PROFILE_DIR/fixtures"
FIXTURE="$FIXTURE_DIR/oversized-single-line.txt"
LOG_DIR="$PROFILE_DIR/runs"

if [[ ! -x "$EDITOR" ]]; then
  printf 'error: editor is not built: %s\n' "$EDITOR" >&2
  exit 2
fi

python3 "$EDITOR_ROOT/scripts/generate-large-document-workloads.py" \
  --output-dir "$FIXTURE_DIR" --large-mib 16 --dense-mib 16
mkdir -p -- "$LOG_DIR"

for ((run = 1; run <= 30; ++run)); do
  log_file="$LOG_DIR/run-$run.log"
  working_file="$LOG_DIR/document-$run.txt"
  save_as_target="$working_file.save-as-target"
  cp -- "$FIXTURE" "$working_file"
  printf 'external save target\n' >"$save_as_target"
  if ! env PLAINROOT_EDITOR_LARGE_DOCUMENTS=1 \
      PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS=1 \
      "$EDITOR" "$working_file" >"$log_file" 2>&1; then
    cat -- "$log_file" >&2
    printf 'error: editor profile process %u failed\n' "$run" >&2
    exit 1
  fi
  if ! rg -q -F \
      'op=line-window-key-profile success=1 edit=1 save=1 conflict=1 overwrite=1 enter_guard=1 shift_enter_guard=1' \
      "$log_file"; then
    cat -- "$log_file" >&2
    printf 'error: editor profile process %u did not complete\n' "$run" >&2
    exit 1
  fi
  if ! python3 - "$FIXTURE" "$working_file" <<'PY'
import sys
from pathlib import Path

source_path, saved_path = map(Path, sys.argv[1:])
source = source_path.read_bytes()
saved_files = (saved_path, Path(str(saved_path) + ".save-as-target"))
prefix = b"before\n"
insert_at = len(prefix) + 8192 // 2
# Moving backward keeps a four-byte overlap with the previous source window.
insert_at += 4
expected = source[:insert_at] + b"z" + source[insert_at:]
for saved_file in saved_files:
    saved = saved_file.read_bytes()
    if saved != expected:
        print(
            f"error: saved file mismatch: path={saved_file} "
            f"source={len(source)} saved={len(saved)} "
            f"expected={len(expected)} insert_at={insert_at}",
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

python3 - "$LOG_DIR" "$FIXTURE" <<'PY'
import re
import sys
from pathlib import Path

log_dir = Path(sys.argv[1])
fixture = Path(sys.argv[2])
steps = {
    name: []
    for name in (
        "enter",
        "right",
        "left",
        "edit",
        "save",
        "save-conflict",
        "save-overwrite",
    )
}
pattern = re.compile(
    r"step=(enter|right|left|edit|save-conflict|save-overwrite|save) "
    r"success=1 elapsed_ms=([0-9.]+) text_bytes=[0-9]+"
)
for run in range(1, 31):
    log_path = log_dir / f"run-{run}.log"
    for step, duration in pattern.findall(log_path.read_text()):
        steps[step].append(float(duration))

print(
    f"profile=large-line-window runs=30 fixture_bytes={fixture.stat().st_size} "
    "editable_window_bytes=8192 exact_saved_byte_checks=60"
)
for step, durations in steps.items():
    if len(durations) != 30:
        print(
            f"error: step={step} expected=30 actual={len(durations)} "
            f"logs={log_dir}",
            file=sys.stderr,
        )
        sys.exit(1)
    durations.sort()

    def nearest_rank(percentile: int) -> float:
        index = max(0, (len(durations) * percentile + 99) // 100 - 1)
        return durations[index]

    print(
        f"step={step} samples=30 p50_ms={nearest_rank(50):.3f} "
        f"p95_ms={nearest_rank(95):.3f} p99_ms={nearest_rank(99):.3f} "
        f"max_ms={durations[-1]:.3f}"
    )
print(f"per_run_logs={log_dir}")
PY
