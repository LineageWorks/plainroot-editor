#ifndef PLAINROOT_EDITOR_UI_PATHS_HPP
#define PLAINROOT_EDITOR_UI_PATHS_HPP

#include <plainroot/core/path.hpp>

#include <optional>
#include <string>
#include <string_view>

namespace plainroot::editor::detail {

inline std::optional<std::string> absolute_path(std::string_view path) {
  if (path.empty()) return std::nullopt;
  plainroot::core::path::Path result;
  if (plainroot::core::path::absolute(path, result) !=
      PLAINROOT_CORE_FS_OK)
    return std::nullopt;
  return std::string(result.bytes());
}

}  // namespace plainroot::editor::detail

#endif
