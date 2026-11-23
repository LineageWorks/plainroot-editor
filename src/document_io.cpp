#include "document.hpp"

#include <plainroot/core/filesystem.hpp>

#include <cerrno>
#include <fcntl.h>
#include <new>
#include <utility>
#include <unistd.h>

namespace plainroot::editor {
namespace {

plainroot_core_fs_result_v1 result_from_lease_error(int error) {
  switch (error) {
    case ENOENT:
      return PLAINROOT_CORE_FS_NOT_FOUND;
    case EACCES:
    case EPERM:
      return PLAINROOT_CORE_FS_PERMISSION_DENIED;
    case ENOTDIR:
      return PLAINROOT_CORE_FS_NOT_DIRECTORY;
    case EBUSY:
      return PLAINROOT_CORE_FS_BUSY;
    case ENOSPC:
      return PLAINROOT_CORE_FS_NO_SPACE;
    case EROFS:
      return PLAINROOT_CORE_FS_READ_ONLY;
    case ENOMEM:
      return PLAINROOT_CORE_FS_OUT_OF_MEMORY;
    default:
      return PLAINROOT_CORE_FS_IO_ERROR;
  }
}

}  // namespace

Document::MountLease::~MountLease() {
  if (directory_fd_ >= 0) (void)::close(directory_fd_);
}

Document::MountLease::MountLease(MountLease&& other) noexcept
    : directory_fd_(std::exchange(other.directory_fd_, -1)) {}

Document::MountLease& Document::MountLease::operator=(
    MountLease&& other) noexcept {
  if (this == &other) return *this;
  if (directory_fd_ >= 0) (void)::close(directory_fd_);
  directory_fd_ = std::exchange(other.directory_fd_, -1);
  return *this;
}

bool Document::MountLease::acquire_for_file(std::string_view path,
                                             std::int32_t* native_error) {
  if (native_error != nullptr) *native_error = 0;
  std::string parent;
  try {
    const std::size_t slash = path.find_last_of('/');
    if (slash == std::string_view::npos)
      parent = ".";
    else if (slash == 0)
      parent = "/";
    else
      parent.assign(path.substr(0, slash));
  } catch (...) {
    errno = ENOMEM;
    if (native_error != nullptr) *native_error = errno;
    return false;
  }

  const int next_fd = ::open(parent.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC);
  if (next_fd < 0) {
    if (native_error != nullptr) *native_error = errno;
    return false;
  }
  if (directory_fd_ >= 0) (void)::close(directory_fd_);
  directory_fd_ = next_fd;
  return true;
}

bool Document::decode(std::string_view bytes, std::string* text,
                      bool* has_bom, std::string* newline) {
  if (text == nullptr || has_bom == nullptr || newline == nullptr) return false;
  *has_bom = bytes.starts_with("\xef\xbb\xbf");
  if (*has_bom) bytes.remove_prefix(3);
  if (bytes.find('\0') != std::string_view::npos) return false;

  try {
    std::string decoded;
    decoded.reserve(bytes.size());
    *newline = "\n";
    bool have_newline = false;
    for (std::size_t index = 0; index < bytes.size(); ++index) {
      const char value = bytes[index];
      if (value == '\r') {
        const bool crlf = index + 1 < bytes.size() && bytes[index + 1] == '\n';
        if (!have_newline) {
          *newline = crlf ? "\r\n" : "\r";
          have_newline = true;
        }
        decoded.push_back('\n');
        if (crlf) ++index;
      } else if (value == '\n') {
        if (!have_newline) {
          *newline = "\n";
          have_newline = true;
        }
        decoded.push_back('\n');
      } else {
        decoded.push_back(value);
      }
    }
    *text = std::move(decoded);
    return true;
  } catch (...) {
    return false;
  }
}

plainroot_core_fs_result_v1 Document::open(std::string path,
                                            std::int32_t* native_error,
                                            std::uint64_t maximum_bytes) {
  if (native_error != nullptr) *native_error = 0;
  plainroot::core::filesystem::Buffer contents;
  const auto result = plainroot::core::filesystem::read_utf8(
      path, contents, {.maximum_bytes = maximum_bytes}, native_error);
  if (result != PLAINROOT_CORE_FS_OK) return result;

  return open_loaded_utf8(std::move(path), contents.text(), native_error);
}

plainroot_core_fs_result_v1 Document::open_loaded_utf8(
    std::string path, std::string_view contents,
    std::int32_t* native_error) {
  if (native_error != nullptr) *native_error = 0;
  if (path.empty() || path.find('\0') != std::string::npos)
    return PLAINROOT_CORE_FS_INVALID_ARGUMENT;
  if (contents.size() > kMaximumFileBytes) return PLAINROOT_CORE_FS_TOO_LARGE;

  std::string next_text;
  std::string next_newline;
  bool next_bom = false;
  if (!decode(contents, &next_text, &next_bom, &next_newline))
    return PLAINROOT_CORE_FS_INVALID_ARGUMENT;

  try {
    std::string next_saved_text = next_text;
    std::string next_saved_bytes(contents);
    MountLease next_mount_lease;
    if (!next_mount_lease.acquire_for_file(path, native_error)) {
      const int error = native_error == nullptr ? errno : *native_error;
      return result_from_lease_error(error);
    }
    text_.swap(next_text);
    saved_text_.swap(next_saved_text);
    saved_bytes_.swap(next_saved_bytes);
    path_.swap(path);
    newline_.swap(next_newline);
    has_bom_ = next_bom;
    saved_file_exists_ = true;
    selection_ = {0, 0};
    clear_history();
    mount_lease_ = std::move(next_mount_lease);
    return PLAINROOT_CORE_FS_OK;
  } catch (const std::bad_alloc&) {
    return PLAINROOT_CORE_FS_OUT_OF_MEMORY;
  } catch (...) {
    return PLAINROOT_CORE_FS_IO_ERROR;
  }
}

plainroot_core_fs_result_v1 Document::open_recovered_draft(
    std::string_view contents) {
  if (contents.size() > kMaximumFileBytes) return PLAINROOT_CORE_FS_TOO_LARGE;

  std::string next_text;
  std::string next_newline;
  bool next_bom = false;
  if (!decode(contents, &next_text, &next_bom, &next_newline))
    return PLAINROOT_CORE_FS_INVALID_ARGUMENT;

  try {
    text_.swap(next_text);
    path_.clear();
    saved_text_.clear();
    saved_bytes_.clear();
    newline_ = "\n";
    has_bom_ = false;
    saved_file_exists_ = false;
    selection_ = {0, 0};
    clear_history();
    mount_lease_ = MountLease{};
    return PLAINROOT_CORE_FS_OK;
  } catch (const std::bad_alloc&) {
    return PLAINROOT_CORE_FS_OUT_OF_MEMORY;
  } catch (...) {
    return PLAINROOT_CORE_FS_IO_ERROR;
  }
}

std::string Document::serialize() const {
  std::string output;
  output.reserve(text_.size() + (has_bom_ ? 3 : 0));
  if (has_bom_) output.append("\xef\xbb\xbf", 3);
  for (const char value : text_) {
    if (value == '\n') output.append(newline_);
    else output.push_back(value);
  }
  return output;
}

plainroot_core_fs_result_v1 Document::save(
    std::string_view destination, bool overwrite_external,
    std::int32_t* native_error) {
  if (native_error != nullptr) *native_error = 0;
  if (destination.empty() || destination.find('\0') != std::string_view::npos)
    return PLAINROOT_CORE_FS_INVALID_ARGUMENT;

  const bool same_path = destination == path_;
  plainroot::core::filesystem::Metadata metadata;
  const auto stat_result = plainroot::core::filesystem::stat(
      destination, metadata, native_error);
  const bool exists = stat_result == PLAINROOT_CORE_FS_OK;
  if (stat_result != PLAINROOT_CORE_FS_OK &&
      stat_result != PLAINROOT_CORE_FS_NOT_FOUND)
    return stat_result;
  if (exists && metadata.kind != PLAINROOT_CORE_FS_ENTRY_REGULAR_FILE)
    return metadata.kind == PLAINROOT_CORE_FS_ENTRY_DIRECTORY
               ? PLAINROOT_CORE_FS_IS_DIRECTORY
               : PLAINROOT_CORE_FS_SYMLINK_REJECTED;

  if (!overwrite_external) {
    if (same_path && saved_file_exists_ != exists)
      return PLAINROOT_CORE_FS_BUSY;
    if (!same_path && exists) return PLAINROOT_CORE_FS_BUSY;
    if (same_path && exists) {
      plainroot::core::filesystem::Buffer current;
      const auto read_result = plainroot::core::filesystem::read_bytes(
          destination, current, {}, native_error);
      if (read_result != PLAINROOT_CORE_FS_OK) return read_result;
      const std::string_view current_bytes = current.text();
      if (current_bytes != saved_bytes_) return PLAINROOT_CORE_FS_BUSY;
    }
  }

  std::string bytes;
  std::string next_path;
  std::string next_saved_text;
  try {
    bytes = serialize();
    next_path.assign(destination);
    next_saved_text = text_;
  } catch (...) {
    return PLAINROOT_CORE_FS_OUT_OF_MEMORY;
  }

  MountLease next_mount_lease;
  if (!next_mount_lease.acquire_for_file(destination, native_error)) {
    const int error = native_error == nullptr ? errno : *native_error;
    return result_from_lease_error(error);
  }

  plainroot::core::filesystem::WriteOptions options;
  options.flags = PLAINROOT_CORE_FS_WRITE_DURABLE;
  if (exists)
    options.flags |= PLAINROOT_CORE_FS_WRITE_PRESERVE_PERMISSIONS;
  const auto result = plainroot::core::filesystem::write_utf8(
      destination, bytes, options, native_error);
  if (result != PLAINROOT_CORE_FS_OK &&
      result != PLAINROOT_CORE_FS_COMMITTED_NOT_DURABLE)
    return result;

  path_.swap(next_path);
  saved_bytes_.swap(bytes);
  saved_text_.swap(next_saved_text);
  saved_file_exists_ = true;
  mount_lease_ = std::move(next_mount_lease);
  return result;
}

}  // namespace plainroot::editor
