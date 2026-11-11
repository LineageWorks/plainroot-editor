#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;

bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

bool await_request(LargeDocumentSource &source, std::uint64_t request_id,
                   ViewCompletion *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 20s;
  while (std::chrono::steady_clock::now() < deadline) {
    (void)source.wait_for_completion(100ms);
    ViewCompletion completion;
    while (source.take_completion(&completion)) {
      if (completion.request_id == request_id) {
        *result = std::move(completion);
        return true;
      }
    }
  }
  return false;
}

bool request_window(LargeDocumentSource &source, std::uint64_t offset,
                    ViewCompletion *completion) {
  std::uint64_t request_id = 0;
  return source.request_line_window(1, 1, 1, offset, 1, &request_id) ==
             RequestStatus::queued &&
         await_request(source, request_id, completion);
}

bool queue_window(LargeDocumentSource &source, std::uint64_t offset,
                  std::uint64_t *request_id) {
  return source.request_line_window(1, 1, 1, offset, 1, request_id) ==
         RequestStatus::queued;
}

bool runs_cover_window(
    const plainroot::editor::prototype::ViewLine &line) {
  if (line.source_bidi_visual_runs.empty()) return false;
  std::vector<plainroot_render_text_bidi_source_visual_run_v1> logical_runs =
      line.source_bidi_visual_runs;
  std::sort(logical_runs.begin(), logical_runs.end(),
            [](const auto &left, const auto &right) {
              return left.byte_start < right.byte_start;
            });
  std::uint64_t next = line.window_offset;
  for (const auto &run : logical_runs) {
    if (run.byte_start != next || run.byte_end <= run.byte_start) return false;
    next = run.byte_end;
  }
  return next == line.window_offset + line.utf8.size();
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const std::filesystem::path path =
      std::filesystem::path(argv[1]) / "large-document-source-bidi.txt";
  std::string document(280 * 1024, 'x');
  const std::uint64_t mixed_offset = document.size();
  document += " (\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7) PlainrootDE 123 ";
  document.append(7 * 1024 * 1024, 'z');
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output ||
        !output.write(document.data(),
                      static_cast<std::streamsize>(document.size()))) {
      std::cerr << "FAIL: write mixed-script oversized-line fixture\n";
      return 1;
    }
  }

  LargeDocumentSource source(path.string());
  if (!check(source.start(), "starts the large-document worker") ||
      !check(source.wait_for_index(20s) && source.progress().index_complete,
             "indexes the complete long paragraph"))
    return 1;

  std::uint64_t superseded_request_id = 0;
  std::uint64_t latest_request_id = 0;
  if (!check(queue_window(source, mixed_offset, &superseded_request_id),
             "queues an initial long-line viewport") ||
      !check(queue_window(source, mixed_offset + 12 * 1024,
                          &latest_request_id),
             "queues a newer horizontal viewport"))
    return 1;

  ViewCompletion superseded_completion;
  if (!check(await_request(source, superseded_request_id,
                           &superseded_completion),
             "receives the superseded viewport completion") ||
      !check(superseded_completion.error == SourceError::none &&
                 superseded_completion.lines.size() == 1 &&
                 superseded_completion.lines[0]
                     .source_bidi_analysis_cancelled &&
                 !superseded_completion.lines[0].source_bidi_window_resolved,
             "newer work cancels the active full-paragraph bidi scan"))
    return 1;

  ViewCompletion completion;
  if (!check(await_request(source, latest_request_id, &completion),
             "resolves the newest viewport after cancellation") ||
      !check(completion.error == SourceError::none &&
                 completion.lines.size() == 1 &&
                 completion.lines[0].windowed,
             "returns the bounded line window"))
    return 1;
  const auto &line = completion.lines[0];
  if (!check(line.source_bidi_window_resolved,
             "worker resolves source bidi runs for the long paragraph") ||
      !check(line.source_bidi_paragraph_level == 0,
             "retains the paragraph base direction") ||
      !check(runs_cover_window(line),
             "source runs exactly cover the visible logical byte window"))
    return 1;

  const auto memory = source.memory_profile();
  if (!check(memory.bidi_analysis_capacity_bytes > 0 &&
                 memory.bidi_analysis_capacity_bytes <= 16 * 1024 * 1024,
             "retains a bounded bidi index for window navigation"))
    return 1;

  ViewCompletion second_window;
  if (!check(request_window(source, mixed_offset + 24 * 1024,
                            &second_window) &&
                 second_window.error == SourceError::none &&
                 second_window.lines.size() == 1 &&
                 second_window.lines[0].source_bidi_window_resolved,
             "reuses indexed paragraph state for another horizontal window"))
    return 1;
  if (!check(source.memory_profile().bidi_analysis_capacity_bytes ==
                 memory.bidi_analysis_capacity_bytes,
             "keeps bidi analysis memory stable while panning one line"))
    return 1;
  return 0;
}
