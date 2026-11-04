#include "../src/open_path_queue.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

void require(bool condition, const char* message) {
  if (condition) return;
  std::cerr << "FAIL: " << message << '\n';
  std::exit(EXIT_FAILURE);
}

}  // namespace

int main() {
  using plainroot::editor::detail::PendingOpenPath;
  using plainroot::editor::detail::assign_open_paths;

  std::deque<PendingOpenPath> queue;
  queue.push_back({"session-first.txt", "", false});
  require(assign_open_paths(queue,
                            {"selected-one.txt", "", "selected-two.txt"},
                            true),
          "append selected paths while a document load is pending");
  require(queue.size() == 3U, "append skips empty paths");
  require(queue[0].path == "session-first.txt" &&
              queue[1].path == "selected-one.txt" &&
              queue[2].path == "selected-two.txt",
          "appended portal selections preserve queue order");

  require(assign_open_paths(queue, {"replacement.txt"}, false),
          "replace queued paths for a new open request");
  require(queue.size() == 1U && queue.front().path == "replacement.txt",
          "replacement removes older queued paths");

  require(assign_open_paths(queue, {}, false),
          "replace queued paths with an empty request");
  require(queue.empty(), "empty replacement clears older queued paths");

  queue.push_back({"replacement.txt", "", false});
  require(assign_open_paths(queue, {"", ""}, true),
          "all-empty request is accepted as an empty no-op");
  require(queue.size() == 1U && queue.front().path == "replacement.txt",
          "empty append leaves the current queue intact");
  return EXIT_SUCCESS;
}
