#pragma once

#include <cstddef>
#include <string>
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
  bool load(SessionState* state, bool* found, std::string* error) const;
  bool save(const SessionState& state, std::string* error) const;

 private:
  std::string path_;
};

}  // namespace plainroot::editor
