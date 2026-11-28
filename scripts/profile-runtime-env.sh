#!/usr/bin/env bash

plainroot_editor_prepare_profile_runtime() {
  local editor_path="${1:?editor path is required}"
  local workspace_root="${2:?workspace root is required}"
  local profile_dir="${3:?profile directory is required}"
  local editor_real_path runtime_mode=workspace
  local stage_prefix stage_library_dirs workspace_library_dirs library_path
  local initial_ldd_output ldd_output resolved_libraries="" resolved_count=0
  local line library_name resolved_path resolved_dir candidate project_build_dir
  local -a workspace_build_dirs=() runtime_dirs=() stage_build_dirs=()
  local -A seen_build_dirs=()

  source "$workspace_root/scripts/workspace-paths.sh"
  local build_root
  build_root="$(workspace_build_root "$workspace_root")"
  workspace_library_dirs="$(workspace_library_path "$build_root")"
  IFS=: read -r -a workspace_build_dirs <<<"$workspace_library_dirs"

  stage_prefix="${PLAINROOT_STAGED_PREFIX:-${PLAINROOT_STAGE_ROOT:-$workspace_root/.stage}/usr}"
  for candidate in "$stage_prefix/lib" "$stage_prefix/lib64" "$stage_prefix"/lib/*-linux-gnu*; do
    [[ -d "$candidate" ]] && stage_build_dirs+=("$candidate")
  done
  if ((${#stage_build_dirs[@]})); then
    printf -v stage_library_dirs '%s:' "${stage_build_dirs[@]}"
    stage_library_dirs="${stage_library_dirs%:}"
  fi

  if ! editor_real_path="$(readlink -f -- "$editor_path")"; then
    printf 'error: cannot resolve editor binary: %s\n' "$editor_path" >&2
    return 2
  fi

  case "$editor_real_path" in
    "$stage_prefix/"*)
      runtime_mode=stage
      runtime_dirs=("${stage_build_dirs[@]}")
      library_path="$stage_library_dirs"
      ;;
    *)
      if [[ -z "$workspace_library_dirs" ]]; then
        printf 'error: no configured API, Desktop, or Consumers build libraries found\n' >&2
        return 2
      fi
      if ! initial_ldd_output="$(LD_LIBRARY_PATH="$workspace_library_dirs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" ldd "$editor_real_path" 2>&1)"; then
        printf 'error: could not inspect editor dependencies:\n%s\n' \
          "$initial_ldd_output" >&2
        return 2
      fi
      if grep -q 'not found' <<<"$initial_ldd_output"; then
        printf 'error: editor has unresolved runtime dependencies:\n%s\n' \
          "$initial_ldd_output" >&2
        return 2
      fi
      while IFS= read -r line; do
        if [[ "$line" =~ ^[[:space:]]*(libplainroot-[^[:space:]]+)[[:space:]]+\=\>[[:space:]]+([^[:space:]]+) ]]; then
          library_name="${BASH_REMATCH[1]}"
          resolved_path="${BASH_REMATCH[2]}"
          project_build_dir=""
          for candidate in "${workspace_build_dirs[@]}"; do
            if [[ -e "$candidate/$library_name" ]]; then
              project_build_dir="$candidate"
              break
            fi
          done
          if [[ -z "$project_build_dir" ]]; then
            printf 'error: workspace build does not contain %s required by %s\n' \
              "$library_name" "$editor_real_path" >&2
            return 2
          fi
          if [[ -z "${seen_build_dirs[$project_build_dir]+present}" ]]; then
            runtime_dirs+=("$project_build_dir")
            seen_build_dirs["$project_build_dir"]=1
          fi
        fi
      done <<<"$initial_ldd_output"
      printf -v library_path '%s:' "${runtime_dirs[@]}"
      library_path="${library_path%:}"
      ;;
  esac

  if ((${#runtime_dirs[@]} == 0)); then
    printf 'error: no workspace or staged Plainroot library directories found\n' >&2
    return 2
  fi

  export LD_LIBRARY_PATH="${library_path}${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
  if ! ldd_output="$(ldd "$editor_real_path" 2>&1)"; then
    printf 'error: could not inspect editor runtime dependencies:\n%s\n' \
      "$ldd_output" >&2
    return 2
  fi
  if grep -q 'not found' <<<"$ldd_output"; then
    printf 'error: editor has unresolved runtime dependencies:\n%s\n' \
      "$ldd_output" >&2
    return 2
  fi

  while IFS= read -r line; do
    if [[ "$line" =~ ^[[:space:]]*(libplainroot-[^[:space:]]+)[[:space:]]+\=\>[[:space:]]+([^[:space:]]+) ]]; then
      library_name="${BASH_REMATCH[1]}"
      resolved_path="${BASH_REMATCH[2]}"
      resolved_dir="${resolved_path%/*}"
      if [[ "$runtime_mode" == stage ]]; then
        case ":$stage_library_dirs:" in
          *":$resolved_dir:"*) ;;
          *)
            printf 'error: %s resolved outside the staged libraries: %s\n' \
              "$library_name" "$resolved_path" >&2
            return 2
            ;;
        esac
      else
        case ":$workspace_library_dirs:" in
          *":$resolved_dir:"*) ;;
          *)
            printf 'error: %s resolved outside the workspace libraries: %s\n' \
              "$library_name" "$resolved_path" >&2
            return 2
            ;;
        esac
      fi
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
