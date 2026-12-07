#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::CompletionKind;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;

bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

struct RemoveFixture final {
  explicit RemoveFixture(std::filesystem::path value)
      : path(std::move(value)) {}
  ~RemoveFixture() {
    std::error_code error;
    std::filesystem::remove(path, error);
  }

  std::filesystem::path path;
};

bool write_mixed_line_fixture(const std::filesystem::path &path,
                              std::uint64_t *mixed_offset) {
  if (mixed_offset == nullptr)
    return false;
  constexpr std::uint64_t document_bytes = 256 * 1024 * 1024;
  constexpr std::uint64_t first_strong_offset = document_bytes / 2;
  constexpr std::size_t chunk_bytes = 64 * 1024;
  std::string pattern = "abc \xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 xyz 123";
  if (pattern.size() > 32)
    return false;
  pattern.append(32 - pattern.size(), ' ');

  std::array<char, chunk_bytes> chunk{};
  for (std::size_t offset = 0; offset < chunk.size(); offset += pattern.size())
    std::memcpy(chunk.data() + offset, pattern.data(), pattern.size());

  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output)
    return false;
  std::array<char, chunk_bytes> weak_prefix{};
  weak_prefix.fill('1');
  for (std::uint64_t written = 0; written < first_strong_offset;
       written += weak_prefix.size()) {
    output.write(weak_prefix.data(),
                 static_cast<std::streamsize>(weak_prefix.size()));
    if (!output)
      return false;
  }
  for (std::uint64_t written = first_strong_offset; written < document_bytes;
       written += chunk.size()) {
    output.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    if (!output)
      return false;
  }
  output.close();
  if (!output)
    return false;
  *mixed_offset = first_strong_offset;
  return true;
}

bool await_request_kind(LargeDocumentSource &source,
                        std::uint64_t request_id, CompletionKind kind,
                        ViewCompletion *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 120s;
  while (std::chrono::steady_clock::now() < deadline) {
    (void)source.wait_for_completion(100ms);
    ViewCompletion completion;
    while (source.take_completion(&completion)) {
      if (completion.request_id == request_id && completion.kind == kind) {
        *result = std::move(completion);
        return true;
      }
    }
  }
  return false;
}

bool request_window(LargeDocumentSource &source, std::uint64_t offset,
                    ViewCompletion *completion) {
  if (completion == nullptr) return false;
  std::uint64_t request_id = 0;
  if (source.request_line_window(1, 1, 1, offset, 1, &request_id) !=
      RequestStatus::queued)
    return false;

  const auto deadline = std::chrono::steady_clock::now() + 120s;
  while (std::chrono::steady_clock::now() < deadline) {
    (void)source.wait_for_completion(100ms);
    ViewCompletion result;
    while (source.take_completion(&result)) {
      if (result.request_id != request_id) continue;
      if (result.kind == CompletionKind::view) {
        if (result.error != SourceError::none || result.lines.size() != 1)
          return false;
        if (result.source_bidi_refinement_pending) continue;
        if (!result.lines[0].source_bidi_window_resolved) return false;
        *completion = std::move(result);
        return true;
      }
      if (result.kind == CompletionKind::source_bidi_refinement) {
        *completion = std::move(result);
        return true;
      }
    }
  }
  return false;
}

bool queue_window(LargeDocumentSource &source, std::uint64_t offset,
                  std::uint64_t *request_id) {
  return source.request_line_window(1, 1, 1, offset, 1, request_id) ==
         RequestStatus::queued;
}

bool wait_for_active_bidi_request(LargeDocumentSource &source,
                                  std::uint64_t request_id) {
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    if (source.active_bidi_request_id() == request_id) return true;
    std::this_thread::sleep_for(1ms);
  }
  return false;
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
  const RemoveFixture remove_fixture(path);
  std::uint64_t mixed_offset = 0;
  if (!write_mixed_line_fixture(path, &mixed_offset)) {
    std::cerr << "FAIL: write 256 MiB mixed-script line fixture\n";
    return 1;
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
      !check(wait_for_active_bidi_request(source, superseded_request_id),
             "starts resolving the initial long-line viewport") ||
      !check(queue_window(source, mixed_offset + 12 * 1024,
                          &latest_request_id),
             "queues a newer horizontal viewport"))
    return 1;

  ViewCompletion superseded_completion;
  if (!check(await_request_kind(
                 source, superseded_request_id,
                 plainroot::editor::prototype::CompletionKind::
                     source_bidi_refinement,
                 &superseded_completion),
             "receives the superseded viewport completion"))
    return 1;
  const bool bidi_scan_cancelled =
      (superseded_completion.lines.empty() &&
       superseded_completion.error == SourceError::cancelled) ||
      (superseded_completion.lines.size() == 1 &&
       !superseded_completion.lines[0].source_bidi_window_resolved &&
       (superseded_completion.error == SourceError::cancelled ||
        superseded_completion.lines[0].source_bidi_analysis_cancelled));
  if (!check(bidi_scan_cancelled,
             "newer work cancels or supersedes the active full-paragraph "
             "bidi scan")) {
    if (superseded_completion.lines.size() == 1) {
      std::cerr << "  error="
                << static_cast<int>(superseded_completion.error)
                << " cancelled="
                << superseded_completion.lines[0]
                       .source_bidi_analysis_cancelled
                << " resolved="
                << superseded_completion.lines[0].source_bidi_window_resolved
                << " windowed=" << superseded_completion.lines[0].windowed
                << " line_bytes="
                << superseded_completion.lines[0].byte_length
                << " window_offset="
                << superseded_completion.lines[0].window_offset
                << " summary=" << static_cast<int>(
                       superseded_completion.lines[0].paragraph_summary.kind)
                << " complete_paragraph="
                << superseded_completion.lines[0]
                       .shaping_context_is_complete_paragraph
                << '\n';
    }
    return 1;
  }

  ViewCompletion completion;
  if (!check(await_request_kind(
                 source, latest_request_id,
                 plainroot::editor::prototype::CompletionKind::
                     source_bidi_refinement,
                 &completion),
             "resolves the newest viewport after cancellation") ||
      !check(completion.error == SourceError::none &&
                 completion.lines.size() == 1 &&
                 completion.lines[0].windowed,
             "returns the bounded line window"))
    return 1;
  const auto &line = completion.lines[0];
  const bool has_rtl_run = std::any_of(
      line.source_bidi_visual_runs.begin(), line.source_bidi_visual_runs.end(),
      [](const auto &run) { return (run.resolved_level & 1u) != 0; });
  if (!check(line.source_bidi_window_resolved,
             "worker resolves source bidi runs for the long paragraph") ||
      !check(line.source_bidi_paragraph_level == 0,
             "retains the paragraph base direction") ||
      !check(line.paragraph_summary.base_direction ==
                 plainroot::editor::prototype::kParagraphDirectionLtr,
             "indexes paragraph direction before the first strong character") ||
      !check(has_rtl_run,
             "resolves mixed-script runs at a distant 256 MiB viewport") ||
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
