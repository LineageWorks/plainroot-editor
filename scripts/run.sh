#!/usr/bin/env bash
set -Eeuo pipefail

PROJECT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
DESKTOP_DIR="${PLAINROOT_DESKTOP_ROOT:-$(cd -- "$PROJECT_DIR/../plainroot-desktop" && pwd -P)}"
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
  "${PLAINROOT_LOCALE:-system}" "$PROJECT_DIR/build/po" \
  "$PROJECT_DIR/build/plainroot-editor" "$@"
