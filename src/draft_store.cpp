#include "draft_store.hpp"

#include <plainroot/core/filesystem.hpp>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace plainroot::editor {
namespace {

bool valid_id(std::string_view id) {
  if (!id.starts_with("draft-") || !id.ends_with(".txt")) return false;
  id.remove_prefix(6);
  id.remove_suffix(4);
  bool previous_separator = true;
  for (const char value : id) {
    if (value == '-') {
      if (previous_separator) return false;
      previous_separator = true;
    } else if (value >= '0' && value <= '9') {
      previous_separator = false;
    } else {
      return false;
    }
  }
  return !id.empty() && !previous_separator;
}

std::string cache_directory() {
  const char* xdg_cache = std::getenv("XDG_CACHE_HOME");
  if (xdg_cache != nullptr && *xdg_cache != '\0' &&
      std::filesystem::path(xdg_cache).is_absolute())
    return (std::filesystem::path(xdg_cache) / "plainroot" / "editor" /
            "drafts")
        .native();

  const char* home = std::getenv("HOME");
  if (home == nullptr || *home == '\0' ||
      !std::filesystem::path(home).is_absolute())
    return {};
  return (std::filesystem::path(home) / ".cache" / "plainroot" / "editor" /
          "drafts")
      .native();
}

}  // namespace

DraftStore::~DraftStore() { shutdown(); }

bool DraftStore::initialize(std::function<void()> wakeup, std::string* error) {
  if (initialized_) return true;
  cache_directory_ = cache_directory();
  if (cache_directory_.empty()) {
    if (error != nullptr) *error = "No absolute XDG cache or home directory is available.";
    return false;
  }

  std::int32_t native_error = 0;
  auto result = plainroot::core::filesystem::create_directories(
      cache_directory_, &native_error);
  if (result != PLAINROOT_CORE_FS_OK) {
    if (error != nullptr) *error = "Unable to create the editor draft cache.";
    return false;
  }

  plainroot::core::filesystem::Metadata metadata;
  result = plainroot::core::filesystem::stat(cache_directory_, metadata,
                                             false, &native_error);
  if (result != PLAINROOT_CORE_FS_OK ||
      metadata.kind != PLAINROOT_CORE_FS_ENTRY_DIRECTORY ||
      ::chmod(cache_directory_.c_str(), S_IRWXU) != 0) {
    if (error != nullptr) *error = "Unable to secure the editor draft cache.";
    return false;
  }

  wakeup_ = std::move(wakeup);
  try {
    worker_ = std::thread([this] { run_worker(); });
  } catch (...) {
    if (error != nullptr) *error = "Unable to start the editor draft cache worker.";
    wakeup_ = {};
    return false;
  }
  initialized_ = true;
  return true;
}

bool DraftStore::list(std::vector<Entry>* entries, std::string* error) {
  if (entries == nullptr || !initialized_) {
    if (error != nullptr) *error = "The editor draft cache is unavailable.";
    return false;
  }

  plainroot::core::filesystem::DirectoryListing listing;
  const auto result = plainroot::core::filesystem::list_directory(
      cache_directory_, listing);
  if (result != PLAINROOT_CORE_FS_OK) {
    if (error != nullptr) *error = "Unable to read the editor draft cache.";
    return false;
  }

  std::vector<Entry> found;
  try {
    found.reserve(listing.size());
    for (std::size_t index = 0; index < listing.size(); ++index) {
      plainroot::core::filesystem::Entry item;
      if (listing.get(index, item) != PLAINROOT_CORE_FS_OK ||
          item.kind != PLAINROOT_CORE_FS_ENTRY_REGULAR_FILE ||
          !valid_id(item.name))
        continue;

      Entry entry;
      entry.id.assign(item.name);
      entry.path = path_for(entry.id);
      plainroot::core::filesystem::Metadata metadata;
      if (plainroot::core::filesystem::stat(entry.path, metadata) !=
              PLAINROOT_CORE_FS_OK ||
          metadata.kind != PLAINROOT_CORE_FS_ENTRY_REGULAR_FILE ||
          metadata.size_bytes > PLAINROOT_CORE_FS_DEFAULT_MAX_READ_BYTES)
        continue;
      if (metadata.size_bytes == 0) {
        // Empty drafts have no recoverable content; prune stale ones instead
        // of showing them as untitled documents.
        remove(entry.id);
        continue;
      }
      entry.modified_seconds = metadata.modified_unix_seconds;
      entry.modified_nanoseconds = metadata.modified_nanoseconds;
      found.push_back(std::move(entry));
    }
    std::sort(found.begin(), found.end(), [](const Entry& first,
                                             const Entry& second) {
      if (first.modified_seconds != second.modified_seconds)
        return first.modified_seconds > second.modified_seconds;
      if (first.modified_nanoseconds != second.modified_nanoseconds)
        return first.modified_nanoseconds > second.modified_nanoseconds;
      return first.id > second.id;
    });
    *entries = std::move(found);
  } catch (...) {
    if (error != nullptr) *error = "Unable to read the editor draft cache.";
    return false;
  }
  return true;
}

std::string DraftStore::create_id() const {
  static std::atomic_uint64_t sequence = 0;
  const auto now = std::chrono::duration_cast<std::chrono::microseconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                       .count();
  std::ostringstream output;
  output << "draft-" << now << '-' << ::getpid() << '-'
         << sequence.fetch_add(1, std::memory_order_relaxed) << ".txt";
  return output.str();
}

std::string DraftStore::path_for(std::string_view id) const {
  if (!valid_id(id) || cache_directory_.empty()) return {};
  return (std::filesystem::path(cache_directory_) / std::string(id)).native();
}

bool DraftStore::schedule(std::string_view id, std::string_view contents,
                          bool immediate) {
  const std::string path = path_for(id);
  if (!initialized_ || path.empty() ||
      contents.size() > PLAINROOT_CORE_FS_DEFAULT_MAX_READ_BYTES)
    return false;
  try {
    PendingOperation operation;
    operation.contents.assign(contents);
    operation.due = std::chrono::steady_clock::now() +
                    (immediate ? std::chrono::milliseconds(0)
                               : std::chrono::milliseconds(650));
    std::lock_guard lock(mutex_);
    if (stopping_) return false;
    pending_.insert_or_assign(std::string(id), std::move(operation));
    condition_.notify_one();
    return true;
  } catch (...) {
    return false;
  }
}

void DraftStore::remove(std::string_view id) {
  const std::string path = path_for(id);
  if (!initialized_ || path.empty()) return;
  try {
    PendingOperation operation;
    operation.remove = true;
    operation.due = std::chrono::steady_clock::now();
    std::lock_guard lock(mutex_);
    if (stopping_) return;
    pending_.insert_or_assign(std::string(id), std::move(operation));
    condition_.notify_one();
  } catch (...) {
    record_error(PLAINROOT_CORE_FS_OUT_OF_MEMORY, 0);
  }
}

std::optional<std::string> DraftStore::take_error() {
  std::lock_guard lock(mutex_);
  if (last_error_.empty()) return std::nullopt;
  std::string error = std::move(last_error_);
  last_error_.clear();
  return error;
}

void DraftStore::flush() {
  std::unique_lock lock(mutex_);
  for (auto& [id, operation] : pending_) {
    (void)id;
    operation.due = std::chrono::steady_clock::now();
  }
  condition_.notify_all();
  condition_.wait(lock, [this] {
    return pending_.empty() && in_flight_ == 0;
  });
}

void DraftStore::shutdown() {
  {
    std::lock_guard lock(mutex_);
    if (!worker_.joinable()) {
      initialized_ = false;
      return;
    }
    stopping_ = true;
    for (auto& [id, operation] : pending_) {
      (void)id;
      operation.due = std::chrono::steady_clock::now();
    }
    condition_.notify_all();
  }
  worker_.join();
  std::lock_guard lock(mutex_);
  initialized_ = false;
  wakeup_ = {};
}

void DraftStore::run_worker() {
  for (;;) {
    std::string id;
    PendingOperation operation;
    {
      std::unique_lock lock(mutex_);
      for (;;) {
        if (stopping_ && pending_.empty()) return;
        if (pending_.empty()) {
          condition_.wait(lock);
          continue;
        }
        auto next = std::min_element(
            pending_.begin(), pending_.end(),
            [](const auto& first, const auto& second) {
              return first.second.due < second.second.due;
            });
        const auto now = std::chrono::steady_clock::now();
        if (next->second.due > now) {
          condition_.wait_until(lock, next->second.due);
          continue;
        }
        id = next->first;
        operation = std::move(next->second);
        pending_.erase(next);
        ++in_flight_;
        break;
      }
    }

    plainroot_core_fs_result_v1 result = PLAINROOT_CORE_FS_OK;
    std::int32_t native_error = 0;
    const std::string path = path_for(id);
    if (operation.remove) {
      std::error_code error;
      const bool removed = std::filesystem::remove(path, error);
      if (error)
        result = error == std::errc::permission_denied
                     ? PLAINROOT_CORE_FS_PERMISSION_DENIED
                     : PLAINROOT_CORE_FS_IO_ERROR;
      else if (!removed)
        result = PLAINROOT_CORE_FS_OK;
    } else {
      plainroot::core::filesystem::WriteOptions options;
      options.flags = PLAINROOT_CORE_FS_WRITE_DURABLE;
      options.file_mode = S_IRUSR | S_IWUSR;
      result = plainroot::core::filesystem::write_utf8(
          path, operation.contents, options, &native_error);
    }

    bool report = false;
    {
      std::lock_guard lock(mutex_);
      --in_flight_;
      if (result != PLAINROOT_CORE_FS_OK) {
        last_error_ = operation.remove
                          ? "Unable to remove a saved editor draft."
                          : "Unable to save an editor recovery draft.";
        report = true;
      }
      condition_.notify_all();
    }
    if (report && wakeup_) wakeup_();
  }
}

void DraftStore::record_error(plainroot_core_fs_result_v1 result,
                              std::int32_t native_error) {
  (void)result;
  (void)native_error;
  std::function<void()> wakeup;
  {
    std::lock_guard lock(mutex_);
    last_error_ = "Unable to save an editor recovery draft.";
    wakeup = wakeup_;
  }
  if (wakeup) wakeup();
}

}  // namespace plainroot::editor
