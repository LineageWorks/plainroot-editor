#pragma once

#include <plainroot/core/filesystem.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace plainroot::editor {

class DraftStore final {
 public:
  struct Entry final {
    std::string id;
    std::string path;
    std::int64_t modified_seconds = 0;
    std::uint32_t modified_nanoseconds = 0;
  };

  DraftStore() = default;
  ~DraftStore();
  DraftStore(const DraftStore&) = delete;
  DraftStore& operator=(const DraftStore&) = delete;

  bool initialize(std::function<void()> wakeup, std::string* error);
  bool available() const { return initialized_; }
  bool list(std::vector<Entry>* entries, std::string* error) const;
  std::string create_id() const;
  std::string path_for(std::string_view id) const;
  bool schedule(std::string_view id, std::string_view contents,
                bool immediate = false);
  void remove(std::string_view id);
  std::optional<std::string> take_error();
  void flush();
  void shutdown();

 private:
  struct PendingOperation final {
    std::string contents;
    std::chrono::steady_clock::time_point due;
    bool remove = false;
  };

  void run_worker();
  void record_error(plainroot_core_fs_result_v1 result, std::int32_t native_error);

  std::string cache_directory_;
  std::function<void()> wakeup_;
  mutable std::mutex mutex_;
  std::condition_variable condition_;
  std::map<std::string, PendingOperation, std::less<>> pending_;
  std::string last_error_;
  std::thread worker_;
  std::size_t in_flight_ = 0;
  bool initialized_ = false;
  bool stopping_ = false;
};

}  // namespace plainroot::editor
