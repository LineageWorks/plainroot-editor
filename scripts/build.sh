#!/usr/bin/env bash
set -Eeuo pipefail

PROJECT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
CONSUMERS_ROOT="$(cd -- "$PROJECT_DIR/.." && pwd -P)"
WORKSPACE_SCRIPT="$CONSUMERS_ROOT/scripts/workspace.sh"

if [[ -n "${PLAINROOT_EDITOR_BUILD_DIR:-}" ]]; then
  case "$PLAINROOT_EDITOR_BUILD_DIR" in
    */plainroot-editor)
      PLAINROOT_CONSUMERS_BUILD_ROOT="${PLAINROOT_EDITOR_BUILD_DIR%/plainroot-editor}"
      export PLAINROOT_CONSUMERS_BUILD_ROOT
      ;;
    *)
      printf 'error: PLAINROOT_EDITOR_BUILD_DIR must end in /plainroot-editor\n' >&2
      exit 2
      ;;
  esac
fi

[[ -x "$WORKSPACE_SCRIPT" ]] || {
  printf 'error: Consumers workspace script not found: %s\n' "$WORKSPACE_SCRIPT" >&2
  exit 1
}
exec "$WORKSPACE_SCRIPT" build-project plainroot-editor
