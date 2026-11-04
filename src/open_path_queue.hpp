#pragma once

#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace plainroot::editor::detail {

struct PendingOpenPath final {
  std::string path;
  std::string draft_id;
  bool recovery_draft = false;
};

// Replaces the queue for a new request or appends a request behind active work.
// Appending is transactional: allocation failure leaves the existing queue
// unchanged.
inline bool assign_open_paths(std::deque<PendingOpenPath>& queue,
                              std::vector<std::string> paths,
                              bool append) noexcept {
  std::deque<PendingOpenPath> pending;
  try {
    for (auto& path : paths) {
      if (path.empty()) continue;
      pending.push_back({std::move(path), {}, false});
    }
  } catch (...) {
    return false;
  }

  if (!append) {
    queue.swap(pending);
    return true;
  }
  if (pending.empty()) return true;

  const std::size_t original_size = queue.size();
  try {
    for (auto& path : pending) queue.push_back(std::move(path));
  } catch (...) {
    while (queue.size() > original_size) queue.pop_back();
    return false;
  }
  return true;
}

}  // namespace plainroot::editor::detail
