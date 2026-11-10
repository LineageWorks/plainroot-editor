#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::EditResult;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;

bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

bool make_fixture(const std::filesystem::path &path) {
  constexpr std::uint64_t kLongLineBytes = 256ULL * 1024 * 1024;
  std::array<char, 64 * 1024> chunk{};
  chunk.fill('L');
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  for (std::uint64_t written = 0; written < kLongLineBytes;) {
    const auto count = static_cast<std::streamsize>(
        std::min<std::uint64_t>(chunk.size(), kLongLineBytes - written));
    output.write(chunk.data(), count);
    if (!output) return false;
    written += static_cast<std::uint64_t>(count);
  }
  return true;
}

bool await_completions(LargeDocumentSource &source, std::size_t expected,
                       std::vector<ViewCompletion> *completions) {
  if (completions == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 30s;
  while (std::chrono::steady_clock::now() < deadline &&
         completions->size() < expected) {
    (void)source.wait_for_completion(100ms);
    ViewCompletion completion;
    while (source.take_completion(&completion))
      completions->push_back(std::move(completion));
    const auto progress = source.progress();
    if (progress.failed) return false;
  }
  return completions->size() >= expected;
}

const ViewCompletion *completion_for(
    const std::vector<ViewCompletion> &completions, std::uint64_t request_id) {
  const auto found = std::find_if(
      completions.begin(), completions.end(),
      [request_id](const ViewCompletion &completion) {
        return completion.request_id == request_id;
      });
  return found == completions.end() ? nullptr : &*found;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const std::filesystem::path fixture =
      std::filesystem::path(argv[1]) /
      "large-document-early-line-window.txt";
  if (!check(make_fixture(fixture), "write 256 MiB single-line fixture"))
    return 1;

  bool ok = true;
  {
    LargeDocumentSource source(fixture.string());
    ok &= check(source.start(), "start the large-document source");

    std::uint64_t placeholder_id = 0;
    std::uint64_t window_id = 0;
    std::uint64_t edit_id = 0;
    ok &= check(source.request_lines(1, 1, 1, &placeholder_id) ==
                    RequestStatus::queued,
                "queue the initial oversized-line placeholder view");
    ok &= check(source.request_line_window(1, 1, 1, 0, 1, &window_id) ==
                    RequestStatus::queued,
                "queue the first line window during indexing");
    ok &= check(source.request_replace(100, 0, "X", 1, &edit_id, 1, 1, 1, 0) ==
                    RequestStatus::queued,
                "queue a visible-window edit during indexing");

    std::vector<ViewCompletion> completions;
    ok &= check(await_completions(source, 3, &completions),
                "complete the placeholder, window, and edit requests");
    const ViewCompletion *placeholder =
        completion_for(completions, placeholder_id);
    const ViewCompletion *window = completion_for(completions, window_id);
    const ViewCompletion *edit = completion_for(completions, edit_id);

    ok &= check(placeholder != nullptr &&
                    placeholder->error == SourceError::none &&
                    !placeholder->index_complete &&
                    placeholder->lines.size() == 1 &&
                    placeholder->lines.front().oversized,
                "return the bounded placeholder before the whole line index");
    ok &= check(window != nullptr && window->error == SourceError::none &&
                    !window->index_complete && window->lines.size() == 1 &&
                    window->lines.front().windowed &&
                    window->lines.front().utf8.size() <=
                        LargeDocumentSource::kMaximumLineBytes &&
                    window->lines.front().utf8.find_first_not_of('L') ==
                        std::string::npos,
                "return the first bounded line window before index completion");
    ok &= check(edit != nullptr && edit->error == SourceError::none &&
                    edit->edit.result == EditResult::applied &&
                    edit->edit.document_revision == 2 &&
                    !edit->edit.line_count_exact,
                "apply an edit to the long line while its index is partial");
    source.stop();
  }

  std::error_code ignored;
  std::filesystem::remove(fixture, ignored);
  return ok ? 0 : 1;
}
