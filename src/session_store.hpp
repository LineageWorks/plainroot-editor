#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace plainroot::editor {

struct SessionDocument final {
  enum class Kind { file, draft };

  Kind kind = Kind::file;
  std::string value;
};

struct SessionState final {
  std::string folder_path;
  std::vector<SessionDocument> documents;
  std::size_t active_index = 0;
};

class SessionStore final {
 public:
  bool initialize(std::string* error);
  bool available() const { return !path_.empty(); }
  std::string_view path() const { return path_; }
  bool load(SessionState* state, bool* found, std::string* error) const;
  bool encode(const SessionState& state, std::string* contents,
              std::string* error) const;
  bool write_encoded(std::string_view contents, std::string* error) const;
  bool save(const SessionState& state, std::string* error) const;
  std::uint32_t load_wrap_column() const;
  bool save_wrap_column(std::uint32_t column) const;

 private:
  std::string path_;
};

}  // namespace plainroot::editor
