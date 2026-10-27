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
WORKSPACE_SCRIPT="$DESKTOP_DIR/scripts/workspace.sh"
BUILD_DIR="${PLAINROOT_EDITOR_BUILD_DIR:-$PROJECT_DIR/build}"

if [[ ! -x "$WORKSPACE_SCRIPT" ]]; then
  printf 'error: PlainrootDE workspace script not found: %s\n' "$WORKSPACE_SCRIPT" >&2
  exit 1
fi

"$WORKSPACE_SCRIPT" build-if-needed

# In the desktop checkout, workspace.sh already builds this submodule in its
# canonical build tree. Keep the local build path for a separate clone.
if [[ -z "${PLAINROOT_EDITOR_BUILD_DIR:-}" &&
      "$DESKTOP_DIR" == "$(cd -- "$PROJECT_DIR/.." && pwd -P)" ]]; then
  exit 0
fi

shopt -s nullglob
pkgconfig_dirs=("$DESKTOP_DIR"/build/plainroot-*/meson-uninstalled)
if ((${#pkgconfig_dirs[@]} == 0)); then
  printf 'error: no PlainrootDE uninstalled package metadata found under %s/build\n' \
    "$DESKTOP_DIR" >&2
  exit 1
fi
pkgconfig_path="$(IFS=:; printf '%s' "${pkgconfig_dirs[*]}")"
export PKG_CONFIG_PATH="$pkgconfig_path"

meson_args=(
  --prefix /usr
  --buildtype "${PLAINROOT_BUILD_TYPE:-debugoptimized}"
  --pkg-config-path "$pkgconfig_path"
)
if [[ -f "$BUILD_DIR/meson-private/coredata.dat" ]]; then
  if [[ -f "$BUILD_DIR/build.ninja" ]]; then
    meson configure "$BUILD_DIR" --clearcache "${meson_args[@]}"
  else
    meson setup --reconfigure "$BUILD_DIR" "$PROJECT_DIR" "${meson_args[@]}"
  fi
else
  meson setup "$BUILD_DIR" "$PROJECT_DIR" "${meson_args[@]}"
fi
meson compile -C "$BUILD_DIR" -j "${PLAINROOT_BUILD_JOBS:-8}"

dependency_info="$(meson introspect --dependencies "$BUILD_DIR")"
for dependency in plainroot-toolkit plainroot-ui plainroot-core plainroot-i18n; do
  if ! grep -Fq "$DESKTOP_DIR/build/$dependency/" <<<"$dependency_info"; then
    printf 'error: editor did not resolve %s from the workspace build at %s\n' \
      "$dependency" "$DESKTOP_DIR/build/$dependency" >&2
    exit 1
  fi
done
