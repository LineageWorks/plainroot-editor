#!/usr/bin/env bash
set -Eeuo pipefail

PROJECT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
DESKTOP_DIR="${PLAINROOT_DESKTOP_ROOT:-$(cd -- "$PROJECT_DIR/../plainroot-desktop" && pwd -P)}"
"$PROJECT_DIR/scripts/build.sh"
exec "$DESKTOP_DIR/scripts/run-localized.sh" \
  "${PLAINROOT_LOCALE:-system}" "$PROJECT_DIR/build/po" \
  "$PROJECT_DIR/build/plainroot-editor" "$@"
