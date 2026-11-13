#!/usr/bin/env bash

plainroot_editor_prepare_profile_runtime() {
  local editor_path="${1:?editor path is required}"
  local workspace_root="${2:?workspace root is required}"
  local profile_dir="${3:?profile directory is required}"
  local build_root="$workspace_root/build"
  local stage_library_dir="$workspace_root/.stage/usr/lib"
  local editor_real_path
  local runtime_mode=workspace
  local library_path
  local ldd_output
  local initial_ldd_output
  local resolved_libraries=""
  local resolved_count=0
  local line
  local library_name
  local resolved_path
  local project_name
  local project_build_dir
  local -a runtime_dirs=()
  local -A seen_build_dirs=()

  if ! editor_real_path="$(readlink -f -- "$editor_path")"; then
    printf 'error: cannot resolve editor binary: %s\n' "$editor_path" >&2
    return 2
  fi

  case "$editor_real_path" in
    "$workspace_root/.stage/"*)
      runtime_mode=stage
      runtime_dirs+=("$stage_library_dir")
      ;;
    *)
      if ! initial_ldd_output="$(ldd "$editor_real_path" 2>&1)"; then
        printf 'error: could not inspect editor dependencies:\n%s\n' \
          "$initial_ldd_output" >&2
        return 2
      fi
      while IFS= read -r line; do
        if [[ "$line" =~ ^[[:space:]]*(libplainroot-[^[:space:]]+)[[:space:]]+\=\>[[:space:]]+([^[:space:]]+) ]]; then
          library_name="${BASH_REMATCH[1]}"
          project_name="${library_name%%.so*}"
          project_build_dir="$build_root/${project_name#lib}"
          if [[ ! -e "$project_build_dir/$library_name" ]]; then
            printf 'error: workspace build is missing %s required by %s\n' \
              "$project_build_dir/$library_name" "$editor_real_path" >&2
            return 2
          fi
          if [[ -z "${seen_build_dirs[$project_build_dir]+present}" ]]; then
            runtime_dirs+=("$project_build_dir")
            seen_build_dirs["$project_build_dir"]=1
          fi
        fi
      done <<<"$initial_ldd_output"
      ;;
  esac

  if ((${#runtime_dirs[@]} == 0)); then
    printf 'error: no workspace or staged Plainroot library directories found\n' >&2
    return 2
  fi

  printf -v library_path '%s:' "${runtime_dirs[@]}"
  library_path="${library_path%:}"
  export LD_LIBRARY_PATH="${library_path}${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

  if ! ldd_output="$(ldd "$editor_real_path" 2>&1)"; then
    printf 'error: could not inspect editor runtime dependencies:\n%s\n' \
      "$ldd_output" >&2
    return 2
  fi
  if rg -q 'not found' <<<"$ldd_output"; then
    printf 'error: editor has unresolved runtime dependencies:\n%s\n' \
      "$ldd_output" >&2
    return 2
  fi

  while IFS= read -r line; do
    if [[ "$line" =~ ^[[:space:]]*(libplainroot-[^[:space:]]+)[[:space:]]+\=\>[[:space:]]+([^[:space:]]+) ]]; then
      library_name="${BASH_REMATCH[1]}"
      resolved_path="${BASH_REMATCH[2]}"
      case "$runtime_mode:$resolved_path" in
        workspace:"$build_root"/*|stage:"$stage_library_dir"/*)
          ;;
        *)
          printf 'error: %s resolved outside the workspace/staged libraries: %s\n' \
            "$library_name" "$resolved_path" >&2
          return 2
          ;;
      esac
      resolved_libraries+="${resolved_libraries:+$'\n'}$library_name=$resolved_path"
      ((resolved_count += 1))
    fi
  done <<<"$ldd_output"

  if ((resolved_count == 0)); then
    printf 'error: editor dependency inspection found no Plainroot shared libraries\n' >&2
    return 2
  fi

  mkdir -p -- "$profile_dir"
  {
    printf 'editor=%s\n' "$editor_real_path"
    printf 'mode=%s\n' "$runtime_mode"
    printf 'LD_LIBRARY_PATH=%s\n' "$LD_LIBRARY_PATH"
    printf '%s\n' "$resolved_libraries"
  } >"$profile_dir/runtime-libraries.txt"
  printf 'Profile library paths saved: %s/runtime-libraries.txt\n' \
    "$profile_dir"
  printf '%s\n' "$resolved_libraries"
}
