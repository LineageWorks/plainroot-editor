#!/usr/bin/env bash
set -Eeuo pipefail

PROJECT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
if [[ -n "${PLAINROOT_DESKTOP_ROOT:-}" ]]; then
  DESKTOP_DIR="$(cd -- "$PLAINROOT_DESKTOP_ROOT" && pwd -P)"
elif [[ -x "$PROJECT_DIR/../scripts/workspace.sh" ]]; then
  DESKTOP_DIR="$(cd -- "$PROJECT_DIR/.." && pwd -P)"
else
  DESKTOP_DIR="$(cd -- "$PROJECT_DIR/../plainroot-desktop" && pwd -P)"
fi
if [[ -z "${PLAINROOT_EDITOR_BUILD_DIR:-}" &&
      "$DESKTOP_DIR" == "$(cd -- "$PROJECT_DIR/.." && pwd -P)" ]]; then
  BUILD_DIR="$DESKTOP_DIR/build/plainroot-editor"
else
  BUILD_DIR="${PLAINROOT_EDITOR_BUILD_DIR:-$PROJECT_DIR/build}"
fi
"$PROJECT_DIR/scripts/build.sh"
library_dirs=()
for candidate in "$DESKTOP_DIR"/build/plainroot-*; do
  [[ -d "$candidate" ]] && library_dirs+=("$candidate")
done
if ((${#library_dirs[@]} == 0)); then
  printf 'error: no PlainrootDE build libraries found under %s/build\n' \
    "$DESKTOP_DIR" >&2
  exit 1
fi
workspace_library_path="$(IFS=:; printf '%s' "${library_dirs[*]}")"
export LD_LIBRARY_PATH="$workspace_library_path${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec "$DESKTOP_DIR/scripts/run-localized.sh" \
  "${PLAINROOT_LOCALE:-system}" "$BUILD_DIR/po" \
  "$BUILD_DIR/plainroot-editor" "$@"
