#!/usr/bin/env bash
set -Eeuo pipefail

PROJECT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
CONSUMERS_ROOT="$(cd -- "$PROJECT_DIR/.." && pwd -P)"
WORKSPACE_SCRIPT="$CONSUMERS_ROOT/scripts/workspace.sh"
RUN_SCRIPT="$CONSUMERS_ROOT/scripts/run-workspace.sh"

[[ -x "$WORKSPACE_SCRIPT" && -x "$RUN_SCRIPT" ]] || {
  printf 'error: Consumers workspace scripts are missing under %s/scripts\n' \
    "$CONSUMERS_ROOT" >&2
  exit 1
}
"$WORKSPACE_SCRIPT" build-if-needed
exec "$RUN_SCRIPT" --locale "${PLAINROOT_LOCALE:-system}" \
  plainroot-editor/po plainroot-editor/plainroot-editor "$@"
