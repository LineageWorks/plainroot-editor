#include "session_store.hpp"

#include <plainroot/core/filesystem.hpp>

#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <string_view>
#include <sys/stat.h>
#include <utility>

namespace plainroot::editor {
namespace {

constexpr std::string_view kHeader = "PLAINROOT-EDITOR-SESSION 1\n";
constexpr std::size_t kMaximumStateBytes = 1024 * 1024;
constexpr std::size_t kMaximumDocuments = 256;
constexpr std::size_t kMaximumPathBytes = 64 * 1024;

void set_error(std::string* error, const char* message) {
  if (error != nullptr) *error = message;
}

std::string state_directory() {
  const char* xdg_state = std::getenv("XDG_STATE_HOME");
  if (xdg_state != nullptr && *xdg_state != '\0' &&
      std::filesystem::path(xdg_state).is_absolute())
    return (std::filesystem::path(xdg_state) / "plainroot" / "editor")
        .native();

  const char* home = std::getenv("HOME");
  if (home == nullptr || *home == '\0' ||
      !std::filesystem::path(home).is_absolute())
    return {};
  return (std::filesystem::path(home) / ".local" / "state" / "plainroot" /
          "editor")
      .native();
}

bool parse_number(std::string_view text, std::size_t* value) {
  if (value == nullptr || text.empty()) return false;
  std::size_t parsed = 0;
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), parsed);
  if (error != std::errc{} || end != text.data() + text.size()) return false;
  *value = parsed;
  return true;
}

bool read_line(std::string_view input, std::size_t* offset,
               std::string_view* line) {
  if (offset == nullptr || line == nullptr || *offset >= input.size())
    return false;
  const std::size_t end = input.find('\n', *offset);
  if (end == std::string_view::npos) return false;
  *line = input.substr(*offset, end - *offset);
  *offset = end + 1;
  return true;
}

bool read_sized_value(std::string_view input, std::size_t* offset,
                      std::string_view field, std::string* value) {
  std::string_view line;
  if (!read_line(input, offset, &line)) return false;
  const std::string prefix = std::string(field) + " ";
  if (!line.starts_with(prefix)) return false;
  std::size_t size = 0;
  if (!parse_number(line.substr(prefix.size()), &size) ||
      size > kMaximumPathBytes || size > input.size() - *offset)
    return false;
  const auto bytes = input.substr(*offset, size);
  *offset += size;
  if (*offset >= input.size() || input[*offset] != '\n' ||
      bytes.find('\0') != std::string_view::npos)
    return false;
  ++*offset;
  value->assign(bytes);
  return true;
}

bool parse_state(std::string_view input, SessionState* state) {
  if (state == nullptr || input.size() > kMaximumStateBytes ||
      !input.starts_with(kHeader))
    return false;
  std::size_t offset = kHeader.size();
  SessionState parsed;
  if (!read_sized_value(input, &offset, "FOLDER", &parsed.folder_path))
    return false;

  std::string_view line;
  if (!read_line(input, &offset, &line) || !line.starts_with("ACTIVE ") ||
      !parse_number(line.substr(7), &parsed.active_index))
    return false;

  std::size_t count = 0;
  if (!read_line(input, &offset, &line) || !line.starts_with("DOCUMENTS ") ||
      !parse_number(line.substr(10), &count) || count > kMaximumDocuments)
    return false;
  try {
    parsed.documents.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
      if (!read_line(input, &offset, &line)) return false;
      SessionDocument document;
      std::string_view type;
      if (line.starts_with("FILE ")) {
        type = "FILE";
        document.kind = SessionDocument::Kind::file;
      } else if (line.starts_with("DRAFT ")) {
        type = "DRAFT";
        document.kind = SessionDocument::Kind::draft;
      } else {
        return false;
      }
      std::size_t size = 0;
      if (!parse_number(line.substr(type.size() + 1), &size) ||
          size > kMaximumPathBytes || size > input.size() - offset)
        return false;
      const auto bytes = input.substr(offset, size);
      offset += size;
      if (offset >= input.size() || input[offset] != '\n' ||
          bytes.find('\0') != std::string_view::npos)
        return false;
      ++offset;
      document.value.assign(bytes);
      if (document.value.empty()) return false;
      parsed.documents.push_back(std::move(document));
    }
  } catch (...) {
    return false;
  }
  if (offset != input.size() ||
      (!parsed.documents.empty() && parsed.active_index >= count) ||
      (parsed.documents.empty() && parsed.active_index != 0))
    return false;
  *state = std::move(parsed);
  return true;
}

bool append_sized_value(std::string* output, std::string_view field,
                        std::string_view value) {
  if (output == nullptr || value.size() > kMaximumPathBytes ||
      value.find('\0') != std::string_view::npos)
    return false;
  output->append(field);
  output->push_back(' ');
  output->append(std::to_string(value.size()));
  output->push_back('\n');
  output->append(value);
  output->push_back('\n');
  return output->size() <= kMaximumStateBytes;
}

bool encode_state(const SessionState& state, std::string* output) {
  if (output == nullptr || state.documents.size() > kMaximumDocuments ||
      (!state.documents.empty() && state.active_index >= state.documents.size()) ||
      (state.documents.empty() && state.active_index != 0))
    return false;
  try {
    output->assign(kHeader);
    if (!append_sized_value(output, "FOLDER", state.folder_path)) return false;
    output->append("ACTIVE ");
    output->append(std::to_string(state.active_index));
    output->append("\nDOCUMENTS ");
    output->append(std::to_string(state.documents.size()));
    output->push_back('\n');
    for (const auto& document : state.documents) {
      const std::string_view type =
          document.kind == SessionDocument::Kind::file ? "FILE" : "DRAFT";
      if (!append_sized_value(output, type, document.value)) return false;
    }
  } catch (...) {
    return false;
  }
  return output->size() <= kMaximumStateBytes;
}

}  // namespace

bool SessionStore::initialize(std::string* error) {
  if (!path_.empty()) return true;
  const std::string directory = state_directory();
  if (directory.empty()) {
    set_error(error, "No absolute XDG state or home directory is available.");
    return false;
  }

  std::int32_t native_error = 0;
  const auto result = plainroot::core::filesystem::create_directories(
      directory, &native_error);
  if (result != PLAINROOT_CORE_FS_OK) {
    set_error(error, "Unable to create editor session storage.");
    return false;
  }
  plainroot::core::filesystem::Metadata metadata;
  if (plainroot::core::filesystem::stat(directory, metadata, false,
                                        &native_error) != PLAINROOT_CORE_FS_OK ||
      metadata.kind != PLAINROOT_CORE_FS_ENTRY_DIRECTORY ||
      ::chmod(directory.c_str(), S_IRWXU) != 0) {
    set_error(error, "Unable to secure editor session storage.");
    return false;
  }
  path_ = (std::filesystem::path(directory) / "session-v1").native();
  return true;
}

bool SessionStore::load(SessionState* state, bool* found,
                        std::string* error) const {
  if (state == nullptr || found == nullptr || path_.empty()) {
    set_error(error, "Editor session storage is unavailable.");
    return false;
  }
  *found = false;
  plainroot::core::filesystem::Buffer buffer;
  plainroot::core::filesystem::ReadOptions options;
  options.maximum_bytes = kMaximumStateBytes;
  const auto result = plainroot::core::filesystem::read_utf8(
      path_, buffer, options);
  if (result == PLAINROOT_CORE_FS_NOT_FOUND) return true;
  bool valid = false;
  if (result == PLAINROOT_CORE_FS_OK) {
    try {
      valid = parse_state(buffer.text(), state);
    } catch (...) {
      valid = false;
    }
  }
  if (!valid) {
    set_error(error, "Unable to read the saved editor session.");
    return false;
  }
  *found = true;
  return true;
}

bool SessionStore::save(const SessionState& state, std::string* error) const {
  std::string contents;
  if (!encode(state, &contents, error)) return false;
  return write_encoded(contents, error);
}

std::uint32_t SessionStore::load_wrap_column() const {
  if (path_.empty()) return 0;
  const auto setting = (std::filesystem::path(path_).parent_path() / "wrap-column").native();
  plainroot::core::filesystem::Buffer buffer;
  plainroot::core::filesystem::ReadOptions options;
  options.maximum_bytes = 16;
  if (plainroot::core::filesystem::read_utf8(setting, buffer, options) != PLAINROOT_CORE_FS_OK)
    return 0;
  std::size_t column = 0;
  return parse_number(buffer.text(), &column) && column <= 1000
      ? static_cast<std::uint32_t>(column) : 0;
}

bool SessionStore::save_wrap_column(std::uint32_t column) const {
  if (path_.empty()) return false;
  const auto setting = (std::filesystem::path(path_).parent_path() / "wrap-column").native();
  plainroot::core::filesystem::WriteOptions options;
  options.flags = PLAINROOT_CORE_FS_WRITE_DURABLE;
  options.file_mode = 0600;
  return plainroot::core::filesystem::write_utf8(setting, std::to_string(column), options) ==
      PLAINROOT_CORE_FS_OK;
}

bool SessionStore::encode(const SessionState& state, std::string* contents,
                          std::string* error) const {
  if (path_.empty()) {
    set_error(error, "Editor session storage is unavailable.");
    return false;
  }
  if (!encode_state(state, contents)) {
    set_error(error, "Editor session state is too large or invalid.");
    return false;
  }
  return true;
}

bool SessionStore::write_encoded(std::string_view contents,
                                 std::string* error) const {
  if (path_.empty() || contents.size() > kMaximumStateBytes) {
    set_error(error, "Editor session storage is unavailable.");
    return false;
  }
  plainroot::core::filesystem::WriteOptions options;
  options.flags = PLAINROOT_CORE_FS_WRITE_DURABLE;
  options.file_mode = S_IRUSR | S_IWUSR;
  if (plainroot::core::filesystem::write_utf8(path_, contents, options) !=
      PLAINROOT_CORE_FS_OK) {
    set_error(error, "Unable to save the editor session.");
    return false;
  }
  return true;
}

}  // namespace plainroot::editor
