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

namespace {
using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;

constexpr std::uint64_t kDocumentBytes = 256ULL * 1024 * 1024;
constexpr std::size_t kChunkBytes = 64 * 1024;

struct FixtureFiles final {
  std::filesystem::path source;
  std::filesystem::path saved;

  ~FixtureFiles() {
    std::error_code ignored;
    std::filesystem::remove(source, ignored);
    std::filesystem::remove(saved, ignored);
  }
};

bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

bool write_single_line(const std::filesystem::path& path) {
  std::array<char, kChunkBytes> chunk{};
  chunk.fill('x');
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  for (std::uint64_t written = 0; written < kDocumentBytes;) {
    const auto count = static_cast<std::streamsize>(
        std::min<std::uint64_t>(chunk.size(), kDocumentBytes - written));
    output.write(chunk.data(), count);
    if (!output) return false;
    written += static_cast<std::uint64_t>(count);
  }
  return static_cast<bool>(output);
}

bool await_request(LargeDocumentSource& source, std::uint64_t request_id,
                   ViewCompletion* result,
                   std::chrono::seconds timeout = 30s) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    source.wait_for_completion(20ms);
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

bool verify_single_line_save(const std::filesystem::path& path,
                             std::uint64_t inserted_offset) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return false;
  std::array<char, kChunkBytes> chunk{};
  std::uint64_t bytes = 0;
  while (input) {
    input.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    const std::streamsize count = input.gcount();
    if (count < 0) return false;
    for (std::streamsize index = 0; index < count; ++index) {
      const std::uint64_t offset = bytes + static_cast<std::uint64_t>(index);
      const char expected = offset == inserted_offset ? 'y' : 'x';
      if (chunk[static_cast<std::size_t>(index)] != expected) return false;
    }
    bytes += static_cast<std::uint64_t>(count);
  }
  return input.eof() && bytes == kDocumentBytes + 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: large-document-single-line-test BUILD_DIR\n";
    return 2;
  }

  const std::filesystem::path build_dir(argv[1]);
  FixtureFiles files{
      build_dir / "plainroot-editor-single-line-256m.txt",
      build_dir / "plainroot-editor-single-line-256m-saved.txt"};
  bool ok = check(write_single_line(files.source),
                  "write the 256 MiB single-line fixture");
  if (!ok) return 1;

  LargeDocumentSource source(files.source.string());
  if (!check(source.start(), "start the large-document source")) return 1;

  std::uint64_t request_id = 0;
  if (!check(source.request_lines(1, 1, 1, &request_id) ==
                 RequestStatus::queued,
             "queue the first viewport request"))
    return 1;
  ViewCompletion initial;
  if (!check(await_request(source, request_id, &initial),
             "receive the first viewport while indexing"))
    return 1;
  if (!check(initial.error == SourceError::none && initial.lines.size() == 1 &&
                 initial.lines[0].oversized && initial.lines[0].utf8.empty(),
             "the visible long row is a bounded placeholder"))
    return 1;
  if (!check(!initial.index_complete,
             "the first viewport arrives before indexing the full file"))
    return 1;

  if (!check(source.wait_for_index(120s),
             "finish indexing the 256 MiB line in the background"))
    return 1;
  const auto progress = source.progress();
  if (!check(!progress.failed && progress.line_count_exact &&
                 progress.index_complete && progress.known_line_starts == 1 &&
                 progress.oversized_line_count == 1 &&
                 progress.bytes_scanned == kDocumentBytes,
             "indexing reports one exact oversized line without failure"))
    return 1;

  request_id = 0;
  if (!check(source.request_lines(1, 1, 1, &request_id) ==
                 RequestStatus::queued,
             "queue the indexed long-line viewport"))
    return 1;
  ViewCompletion indexed;
  if (!check(await_request(source, request_id, &indexed),
             "receive the indexed long-line viewport"))
    return 1;
  if (!check(indexed.error == SourceError::none &&
                 indexed.lines.size() == 1 && indexed.lines[0].oversized &&
                 indexed.lines[0].byte_length == kDocumentBytes &&
                 indexed.lines[0].utf8.empty(),
             "the placeholder reports exact length and retains no text"))
    return 1;

  const auto retained = source.memory_profile();
  ok &= check(retained.total_capacity_bytes() < 1024 * 1024,
              "single-line index and viewport stay below 1 MiB retained");

  const std::uint64_t requested_window_offset = kDocumentBytes / 2;
  request_id = 0;
  if (!check(source.request_line_window(1, 1, 1, requested_window_offset, 1,
                                        &request_id) ==
                 RequestStatus::queued,
             "request a middle window from the 256 MiB line"))
    return 1;
  ViewCompletion window;
  if (!check(await_request(source, request_id, &window),
             "read the middle window from the 256 MiB line"))
    return 1;
  if (!check(window.error == SourceError::none && window.lines.size() == 1 &&
                 window.lines[0].windowed &&
                 window.lines[0].window_offset == requested_window_offset &&
                 window.lines[0].utf8.size() <=
                     LargeDocumentSource::kMaximumLineBytes &&
                 std::all_of(window.lines[0].utf8.begin(),
                             window.lines[0].utf8.end(),
                             [](char value) { return value == 'x'; }),
             "middle window is bounded and matches the 256 MiB source"))
    return 1;

  const std::uint64_t inserted_offset =
      window.lines[0].document_byte_offset + window.lines[0].window_offset + 4;
  request_id = 0;
  if (!check(source.request_replace(
                 inserted_offset, 0, "y", 1, &request_id, 1, 1, 1,
                 window.lines[0].window_offset) == RequestStatus::queued,
             "insert one character inside the 256 MiB line window"))
    return 1;
  ViewCompletion edited;
  if (!check(await_request(source, request_id, &edited),
             "complete the 256 MiB line-window edit"))
    return 1;
  if (!check(edited.error == SourceError::none &&
                 edited.edit.result ==
                     plainroot::editor::prototype::EditResult::applied &&
                 edited.edit.document_revision == 2 &&
                 edited.viewport_included && edited.lines.size() == 1 &&
                 edited.lines[0].windowed && edited.lines[0].byte_length ==
                     kDocumentBytes + 1 &&
                 edited.lines[0].utf8.size() > 4 &&
                 edited.lines[0].utf8[4] == 'y',
             "the 256 MiB line-window edit returns its updated bounded view"))
    return 1;
  ok &= check(source.progress().last_edit_reindex_bytes == 0,
              "256 MiB line-window edit does not rescan the physical line");

  request_id = 0;
  if (!check(source.request_save_as(files.saved.string(), 2, false,
                                    &request_id) == RequestStatus::queued,
             "queue the streamed save of the edited oversized line"))
    return 1;
  ViewCompletion saved;
  if (!check(await_request(source, request_id, &saved, 120s),
             "complete the streamed save"))
    return 1;
  ok &= check(saved.error == SourceError::none && saved.save_committed,
              "the streamed save commits successfully");
  source.stop();

  ok &= check(verify_single_line_save(files.saved, inserted_offset),
              "saved bytes preserve the 256 MiB line and its one-byte edit");
  if (ok) std::cout << "large-document 256 MiB single-line checks passed\n";
  return ok ? 0 : 1;
}
