#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

namespace {
using namespace std::chrono_literals;
using plainroot::editor::prototype::EditResult;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::SourceProgress;
using plainroot::editor::prototype::ViewCompletion;

bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

bool make_fixture(const std::filesystem::path &path) {
  constexpr std::uint64_t kFixtureBytes = 128ULL * 1024 * 1024;
  constexpr std::string_view kLine = "0123456789abcdef\n";
  std::array<char, 64 * 1024> chunk{};
  for (std::size_t offset = 0; offset < chunk.size(); ++offset)
    chunk[offset] = kLine[offset % kLine.size()];

  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  for (std::uint64_t written = 0; written < kFixtureBytes;) {
    const auto count = static_cast<std::streamsize>(
        std::min<std::uint64_t>(chunk.size(), kFixtureBytes - written));
    output.write(chunk.data(), count);
    if (!output) return false;
    written += static_cast<std::uint64_t>(count);
  }
  return true;
}

bool make_long_line_fixture(const std::filesystem::path &path,
                            std::uint64_t *later_row_offset) {
  constexpr std::uint64_t kLongLineBytes = 12ULL * 1024 * 1024;
  std::array<char, 64 * 1024> chunk{};
  chunk.fill('L');
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;

  std::uint64_t prefix_bytes = 0;
  for (std::uint32_t row = 0; row < 14; ++row) {
    if (row == 13 && later_row_offset != nullptr)
      *later_row_offset = prefix_bytes;
    std::string line = "visible row ";
    if (row < 10) line.push_back('0');
    line += std::to_string(row);
    line.push_back('\n');
    output.write(line.data(), static_cast<std::streamsize>(line.size()));
    if (!output) return false;
    prefix_bytes += line.size();
  }

  for (std::uint64_t written = 0; written < kLongLineBytes;) {
    const auto count = static_cast<std::streamsize>(
        std::min<std::uint64_t>(chunk.size(), kLongLineBytes - written));
    output.write(chunk.data(), count);
    if (!output) return false;
    written += static_cast<std::uint64_t>(count);
  }
  output.put('\n');
  for (std::uint32_t row = 0; row < 64; ++row)
    output << "tail row " << row << '\n';
  return static_cast<bool>(output);
}

bool await_request(LargeDocumentSource &source, std::uint64_t request_id,
                   ViewCompletion *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    source.wait_for_completion(2ms);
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

bool request_lines(LargeDocumentSource &source, std::uint64_t revision,
                   ViewCompletion *completion) {
  std::uint64_t request_id = 0;
  return source.request_lines(1, 16, revision, &request_id) ==
             RequestStatus::queued &&
         await_request(source, request_id, completion);
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "usage: large-document-partial-index-test BUILD_DIR\n";
    return 2;
  }

  const std::filesystem::path fixture =
      std::filesystem::path(argv[1]) / "large-document-partial-index.txt";
  const std::filesystem::path long_line_fixture =
      std::filesystem::path(argv[1]) /
      "large-document-partial-long-line.txt";
  if (!check(make_fixture(fixture), "write 128 MiB UTF-8 fixture")) return 1;

  bool ok = true;
  {
    LargeDocumentSource source(fixture.string());
    ok &= check(source.start(), "start the file-backed worker");

    ViewCompletion view;
    ok &= check(request_lines(source, 1, &view),
                "read the initial bounded viewport during indexing");
    ok &= check(view.error == SourceError::none && !view.lines.empty() &&
                    !view.line_count_exact,
                "initial viewport is available before the whole index");

    const auto edit_started = std::chrono::steady_clock::now();
    std::uint64_t edit_id = 0;
    ok &= check(source.request_replace(0, 1, "X", 1, &edit_id, 1, 16) ==
                    RequestStatus::queued,
                "queue a visible-prefix edit during background indexing");
    ViewCompletion edit;
    ok &= check(await_request(source, edit_id, &edit),
                "receive the edit completion without waiting for full index");
    const auto edit_elapsed = std::chrono::steady_clock::now() - edit_started;
    ok &= check(edit.edit.result == EditResult::applied &&
                    edit.error == SourceError::none &&
                    edit.edit.document_revision == 2 &&
                    !edit.edit.line_count_exact,
                "partial-index edit commits with a provisional line count");
    ok &= check(edit.viewport_included && edit.first_line == 1 &&
                    !edit.lines.empty() &&
                    edit.lines.front().utf8 == "X123456789abcdef",
                "partial-index edit returns its bounded updated viewport row");
    ok &= check(edit_elapsed < 2s,
                "edit completion does not wait for a full 128 MiB scan");

    ViewCompletion edited_view;
    ok &= check(request_lines(source, 2, &edited_view),
                "read the edited page while the index is being rebuilt");
    if (!edited_view.lines.empty())
      ok &= check(edited_view.lines.front().utf8 == "X123456789abcdef",
                  "the edited source bytes are visible after index restart");

    ok &= check(source.wait_for_index(45s),
                "finish indexing the edited source in the background");
    const auto progress = source.progress();
    ok &= check(!progress.failed && progress.index_complete &&
                    progress.line_count_exact,
                "index reaches an exact line count after the mutation");

    ViewCompletion final_view;
    ok &= check(request_lines(source, 2, &final_view),
                "read a complete viewport after index repair");
    ok &= check(final_view.error == SourceError::none &&
                    final_view.line_count_exact && !final_view.lines.empty() &&
                    final_view.lines.front().utf8 == "X123456789abcdef",
                "reindexed view retains the edit and valid line offsets");
    source.stop();
  }

  std::uint64_t later_row_offset = 0;
  ok &= check(make_long_line_fixture(long_line_fixture, &later_row_offset),
              "write visible rows followed by a 12 MiB physical line");
  if (ok) {
    LargeDocumentSource source(long_line_fixture.string());
    ok &= check(source.start(), "start the large-line file-backed worker");

    ViewCompletion initial;
    ok &= check(request_lines(source, 1, &initial),
                "read visible rows and a bounded oversized-line placeholder");
    ok &= check(initial.error == SourceError::none &&
                    initial.lines.size() == 15 &&
                    initial.lines.back().oversized &&
                    initial.lines.back().byte_length == 0,
                "large line becomes an elision row without reading its tail");

    const auto scan_deadline = std::chrono::steady_clock::now() + 2s;
    SourceProgress progress;
    do {
      source.wait_for_completion(2ms);
      progress = source.progress();
    } while (progress.bytes_scanned <= later_row_offset &&
             !progress.index_complete &&
             std::chrono::steady_clock::now() < scan_deadline);
    ok &= check(progress.bytes_scanned > later_row_offset &&
                    !progress.index_complete,
                "index remains partial when a later visible row is edited");

    const auto edit_started = std::chrono::steady_clock::now();
    std::uint64_t edit_id = 0;
    ok &= check(source.request_replace(later_row_offset, 0, "X", 1, &edit_id,
                                       1, 16) == RequestStatus::queued,
                "queue an edit in the last visible row during partial indexing");
    ViewCompletion edit;
    ok &= check(await_request(source, edit_id, &edit),
                "receive the later-row edit with its viewport");
    const auto edit_elapsed = std::chrono::steady_clock::now() - edit_started;
    ok &= check(edit.edit.result == EditResult::applied &&
                    edit.error == SourceError::none && edit.viewport_included &&
                    edit.lines.size() == 15 &&
                    edit.lines[13].utf8 == "Xvisible row 13" &&
                    edit.lines.back().oversized &&
                    edit.lines.back().byte_length == 0,
                "edited later row and surrounding elision remain in viewport");
    ok &= check(edit_elapsed < 2s,
                "later-row edit does not scan the 12 MiB line to its end");
    source.stop();
  }

  std::error_code ignored;
  std::filesystem::remove(fixture, ignored);
  std::filesystem::remove(long_line_fixture, ignored);
  return ok ? 0 : 1;
}
