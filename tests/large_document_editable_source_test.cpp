#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace std::chrono_literals;
using plainroot::editor::prototype::EditResult;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;

struct ExpectedLine final {
  std::uint64_t number;
  std::uint64_t offset;
  std::string_view text;
};

bool check(bool condition, std::string_view message) {
  if (condition)
    return true;
  std::cerr << "FAIL: " << message << '\n';
  return false;
}

bool await_request(LargeDocumentSource &source, std::uint64_t request_id,
                   ViewCompletion *result) {
  if (result == nullptr)
    return false;
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (std::chrono::steady_clock::now() < deadline) {
    source.wait_for_completion(100ms);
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

bool read_view(LargeDocumentSource &source, std::uint64_t revision,
               ViewCompletion *completion) {
  std::uint64_t request_id = 0;
  if (source.request_lines(1, 4, revision, &request_id) !=
      RequestStatus::queued)
    return false;
  return await_request(source, request_id, completion);
}

bool read_view_at(LargeDocumentSource &source, std::uint64_t first_line,
                  std::uint32_t line_count, std::uint64_t revision,
                  ViewCompletion *completion) {
  std::uint64_t request_id = 0;
  if (source.request_lines(first_line, line_count, revision, &request_id) !=
      RequestStatus::queued)
    return false;
  return await_request(source, request_id, completion);
}

bool submit_edit(LargeDocumentSource &source, std::uint64_t offset,
                 std::uint64_t remove_bytes, std::string_view inserted,
                 std::uint64_t expected_revision,
                 ViewCompletion *completion) {
  std::uint64_t request_id = 0;
  if (source.request_replace(offset, remove_bytes, inserted,
                             expected_revision, &request_id) !=
      RequestStatus::queued)
    return false;
  return await_request(source, request_id, completion);
}

bool submit_history(LargeDocumentSource &source, bool redo,
                    std::uint64_t expected_revision,
                    ViewCompletion *completion) {
  std::uint64_t request_id = 0;
  const RequestStatus status =
      redo ? source.request_redo(expected_revision, &request_id)
           : source.request_undo(expected_revision, &request_id);
  return status == RequestStatus::queued &&
         await_request(source, request_id, completion);
}

bool submit_save_as(LargeDocumentSource &source, std::string_view path,
                    std::uint64_t expected_revision,
                    ViewCompletion *completion) {
  std::uint64_t request_id = 0;
  return source.request_save_as(path, expected_revision, false, &request_id) ==
             RequestStatus::queued &&
         await_request(source, request_id, completion);
}

bool check_view(const ViewCompletion &completion, std::uint64_t revision,
                const std::vector<ExpectedLine> &expected,
                std::string_view label) {
  bool ok = true;
  ok &= check(completion.error == SourceError::none,
              std::string(label) + ": view succeeds");
  ok &= check(completion.document_revision == revision,
              std::string(label) + ": revision is exact");
  ok &= check(completion.line_count_exact && completion.range_complete,
              std::string(label) + ": exact range is complete");
  ok &= check(completion.lines.size() == expected.size(),
              std::string(label) + ": line count matches");
  const std::size_t count =
      std::min(completion.lines.size(), expected.size());
  for (std::size_t i = 0; i < count; ++i) {
    ok &= check(completion.lines[i].line_number == expected[i].number,
                std::string(label) + ": line number matches");
    ok &= check(completion.lines[i].document_byte_offset == expected[i].offset,
                std::string(label) + ": byte offset matches");
    ok &= check(completion.lines[i].utf8 == expected[i].text,
                std::string(label) + ": UTF-8 bytes match exactly");
  }
  return ok;
}

bool run_contract(const std::filesystem::path &fixture,
                  const std::filesystem::path &streamed_range) {
  const std::string document =
      "first\ncaf\xc3\xa9\n"
      "\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7\n"
      "last";
  {
    std::ofstream output(fixture, std::ios::binary | std::ios::trunc);
    if (!output || !output.write(document.data(),
                                 static_cast<std::streamsize>(document.size())))
      return check(false, "write UTF-8 fixture");
  }

  LargeDocumentSource source(fixture.string());
  if (!check(source.start(), "start source worker"))
    return false;
  if (!check(source.wait_for_index(5s), "complete initial line index"))
    return false;
  const auto initial_progress = source.progress();
  if (!check(!initial_progress.failed && initial_progress.index_complete &&
                 initial_progress.line_count_exact &&
                 initial_progress.known_line_starts == 4,
             "initial index has four exact lines"))
    return false;

  const std::vector<ExpectedLine> original = {
      {1, 0, "first"},
      {2, 6, "caf\xc3\xa9"},
      {3, 12, "\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7"},
      {4, 23, "last"},
  };
  ViewCompletion completion;
  if (!check(read_view(source, 1, &completion), "read initial viewport") ||
      !check_view(completion, 1, original, "initial viewport"))
    return false;

  // "é" occupies bytes 9 and 10; byte offset 10 is inside that code point.
  if (!check(submit_edit(source, 10, 0, "x", 1, &completion),
             "receive mid-codepoint edit result"))
    return false;
  if (!check(completion.edit.result == EditResult::invalid_range &&
                 completion.error == SourceError::out_of_range &&
                 completion.edit.document_revision == 1 &&
                 completion.edit.document_bytes == document.size() &&
                 completion.edit.line_count == 4,
             "mid-codepoint edit is rejected without revision or size change"))
    return false;
  if (!check(read_view(source, 1, &completion),
             "read after rejected mid-codepoint edit") ||
      !check_view(completion, 1, original,
                  "after rejected mid-codepoint edit"))
    return false;

  if (!check(submit_edit(source, 6, 5, "tea", 1, &completion),
             "receive valid replacement result"))
    return false;
  if (!check(completion.edit.result == EditResult::applied &&
                 completion.error == SourceError::none &&
                 completion.edit.document_revision == 2 &&
                 completion.edit.document_bytes == document.size() - 2 &&
                 completion.edit.line_count_exact &&
                 completion.edit.line_count == 4,
             "valid replacement advances revision and preserves line count"))
    return false;

  const std::vector<ExpectedLine> edited = {
      {1, 0, "first"},
      {2, 6, "tea"},
      {3, 10, "\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7"},
      {4, 21, "last"},
  };
  if (!check(read_view(source, 2, &completion), "read edited viewport") ||
      !check_view(completion, 2, edited, "edited viewport"))
    return false;

  if (!check(read_view(source, 1, &completion), "receive stale view result"))
    return false;
  if (!check(completion.error == SourceError::stale_revision &&
                 completion.document_revision == 2 &&
                 completion.lines.empty(),
             "stale viewport is rejected at current revision"))
    return false;

  if (!check(submit_edit(source, 0, 1, "F", 1, &completion),
             "receive stale edit result"))
    return false;
  if (!check(completion.edit.result == EditResult::stale_revision &&
                 completion.error == SourceError::stale_revision &&
                 completion.edit.document_revision == 2 &&
                 completion.edit.document_bytes == document.size() - 2,
             "stale edit is rejected without advancing revision"))
    return false;
  if (!check(read_view(source, 2, &completion),
             "read after rejected stale edit") ||
      !check_view(completion, 2, edited, "after rejected stale edit"))
    return false;

  if (!check(submit_history(source, false, 2, &completion),
             "receive undo result") ||
      !check(completion.edit.result == EditResult::applied &&
                 completion.edit.document_revision == 3,
             "undo advances revision"))
    return false;
  if (!check(read_view(source, 3, &completion), "read after undo") ||
      !check_view(completion, 3, original, "after undo"))
    return false;

  if (!check(submit_history(source, true, 3, &completion),
             "receive redo result") ||
      !check(completion.edit.result == EditResult::applied &&
                 completion.edit.document_revision == 4,
             "redo advances revision"))
    return false;
  if (!check(read_view(source, 4, &completion), "read after redo") ||
      !check_view(completion, 4, edited, "after redo"))
    return false;

  const int stream_fd = open(streamed_range.c_str(),
                             O_CREAT | O_TRUNC | O_RDWR | O_CLOEXEC, 0600);
  if (!check(stream_fd >= 0, "create empty range-stream sink")) return false;
  std::uint64_t stream_request_id = 0;
  const auto queued = source.request_stream_range(6, 3, 4, stream_fd,
                                                   &stream_request_id);
  close(stream_fd);
  if (!check(queued == RequestStatus::queued,
             "queue revision-checked range stream") ||
      !check(await_request(source, stream_request_id, &completion),
             "receive range-stream completion") ||
      !check(completion.kind ==
                 plainroot::editor::prototype::CompletionKind::stream_range,
             "range stream completion has the right kind") ||
      !check(completion.error == SourceError::none,
             "range stream completes without an error") ||
      !check(completion.stream_bytes_written == 3,
             "range stream reports the exact number of written bytes"))
    return false;
  {
    std::ifstream input(streamed_range, std::ios::binary);
    const std::string copied{std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>()};
    if (!check(input.is_open() && copied == "tea",
               "range stream reads the edited piece-table revision"))
      return false;
  }

  const int stale_fd = open(streamed_range.c_str(),
                            O_TRUNC | O_RDWR | O_CLOEXEC);
  if (!check(stale_fd >= 0, "reopen range sink for stale revision"))
    return false;
  stream_request_id = 0;
  const auto stale_queued = source.request_stream_range(
      0, 5, 3, stale_fd, &stream_request_id);
  close(stale_fd);
  if (!check(stale_queued == RequestStatus::queued,
             "queue stale range-stream request") ||
      !check(await_request(source, stream_request_id, &completion),
             "receive stale range-stream completion") ||
      !check(completion.error == SourceError::stale_revision &&
                 completion.stream_bytes_written == 0,
             "stale range stream is rejected without writing bytes"))
    return false;
  struct stat stream_info {};
  if (!check(stat(streamed_range.c_str(), &stream_info) == 0 &&
                 stream_info.st_size == 0,
             "stale range stream leaves the sink empty"))
    return false;

  source.stop();
  return true;
}

bool run_incremental_save(const std::filesystem::path &fixture,
                          const std::filesystem::path &destination) {
  const std::string original =
      std::string("\xef\xbb\xbf") + "first\r\nsecond\rthird\n";
  {
    std::ofstream output(fixture, std::ios::binary | std::ios::trunc);
    if (!output ||
        !output.write(original.data(),
                      static_cast<std::streamsize>(original.size())))
      return check(false, "write BOM and mixed-line-ending fixture");
  }

  LargeDocumentSource source(fixture.string());
  if (!check(source.start(), "start source for incremental save") ||
      !check(source.wait_for_index(5s), "index save fixture"))
    return false;

  ViewCompletion completion;
  if (!check(submit_edit(source, 0, 5, "ONE", 1, &completion),
             "queue edit before incremental save") ||
      !check(completion.edit.result == EditResult::applied &&
                 completion.edit.document_revision == 2,
             "edit advances save source revision"))
    return false;

  if (!check(submit_save_as(source, destination.native(), 2, &completion),
             "queue incremental Save As") ||
      !check(completion.error == SourceError::none &&
                 completion.save_committed &&
                 completion.save_result == PLAINROOT_CORE_FS_OK,
             "incremental Save As commits through the atomic writer"))
    return false;

  const std::string expected =
      std::string("\xef\xbb\xbf") + "ONE\r\nsecond\rthird\n";
  std::ifstream input(destination, std::ios::binary);
  const std::string actual{std::istreambuf_iterator<char>(input),
                           std::istreambuf_iterator<char>()};
  if (!check(input.is_open() && actual == expected,
             "Save As preserves the BOM and exact line-ending bytes"))
    return false;

  {
    std::ofstream external(destination, std::ios::binary | std::ios::trunc);
    external << "external replacement";
  }
  if (!check(submit_save_as(source, destination.native(), 1, &completion),
             "queue stale Save As request") ||
      !check(completion.error == SourceError::stale_revision &&
                 !completion.save_committed,
             "stale Save As request is rejected"))
    return false;
  std::ifstream replaced(destination, std::ios::binary);
  const std::string external{std::istreambuf_iterator<char>(replaced),
                             std::istreambuf_iterator<char>()};
  source.stop();
  return check(external == "external replacement",
               "stale Save As leaves the destination untouched");
}

bool run_local_index_repair(const std::filesystem::path &fixture) {
  constexpr std::uint64_t kRows = 8192;
  constexpr std::uint64_t kLineBytes = 65;
  const std::string row(64, 'a');
  {
    std::ofstream output(fixture, std::ios::binary | std::ios::trunc);
    if (!output) return check(false, "open local-index fixture");
    for (std::uint64_t line = 0; line < kRows; ++line)
      output << row << '\n';
    if (!output) return check(false, "write local-index fixture");
  }

  LargeDocumentSource source(fixture.string());
  if (!check(source.start(), "start local-index source") ||
      !check(source.wait_for_index(5s), "index local-index fixture"))
    return false;
  const auto initial = source.progress();
  const std::uint64_t document_bytes = kRows * kLineBytes;
  if (!check(initial.index_complete &&
                 initial.source_size_bytes == document_bytes &&
                 initial.known_line_starts == kRows + 1,
             "large short-line fixture is indexed exactly"))
    return false;

  constexpr std::uint64_t kEditedLine = 4096;
  constexpr std::uint64_t kInsertOffset =
      (kEditedLine - 1) * kLineBytes + 32;
  ViewCompletion completion;
  if (!check(submit_edit(source, kInsertOffset, 0, "\n", 1, &completion),
             "insert a line break into the indexed document") ||
      !check(completion.edit.result == EditResult::applied &&
                 completion.edit.document_revision == 2 &&
                 completion.edit.line_count == kRows + 2,
             "line insertion updates the exact document line count"))
    return false;
  const auto after_insert = source.progress();
  if (!check(after_insert.index_complete &&
                 after_insert.known_line_starts == kRows + 2 &&
                 after_insert.last_edit_reindex_bytes < document_bytes / 2,
             "line insertion repairs less than half the source index span"))
    return false;

  constexpr std::uint64_t kTailFirstLine = 8189;
  if (!check(read_view_at(source, kTailFirstLine, 4, 2, &completion),
             "read a distant suffix after line insertion"))
    return false;
  const std::uint64_t first_original_line = kTailFirstLine - 1;
  for (std::size_t index = 0; index < completion.lines.size(); ++index) {
    const auto &line = completion.lines[index];
    const std::uint64_t original_line = first_original_line + index;
    if (!check(line.line_number == kTailFirstLine + index &&
                   line.document_byte_offset ==
                       (original_line - 1) * kLineBytes + 1 &&
                   line.utf8 == row,
               "rebased suffix line retains its correct line and byte offset"))
      return false;
  }

  if (!check(submit_history(source, false, 2, &completion),
             "undo the indexed line insertion") ||
      !check(completion.edit.result == EditResult::applied &&
                 completion.edit.document_revision == 3 &&
                 completion.edit.line_count == kRows + 1,
             "undo restores the exact line count"))
    return false;
  const auto after_undo = source.progress();
  if (!check(after_undo.index_complete &&
                 after_undo.last_edit_reindex_bytes < document_bytes / 2,
             "undo repairs only the local index region"))
    return false;

  if (!check(submit_history(source, true, 3, &completion),
             "redo the indexed line insertion") ||
      !check(completion.edit.result == EditResult::applied &&
                 completion.edit.document_revision == 4 &&
                 completion.edit.line_count == kRows + 2,
             "redo restores the exact edited line count"))
    return false;
  const auto after_redo = source.progress();
  source.stop();
  return check(after_redo.index_complete &&
                   after_redo.last_edit_reindex_bytes < document_bytes / 2,
               "redo repairs only the local index region");
}
} // namespace

int main(int argc, char **argv) {
  if (argc != 2)
    return check(false, "expected the Meson build directory argument") ? 0 : 1;

  const std::filesystem::path fixture =
      std::filesystem::path(argv[1]) /
      "plainroot-editor-large-document-editable-source-fixture.txt";
  const std::filesystem::path saved =
      std::filesystem::path(argv[1]) /
      "plainroot-editor-large-document-save-fixture.txt";
  const std::filesystem::path indexed =
      std::filesystem::path(argv[1]) /
      "plainroot-editor-large-document-local-index-fixture.txt";
  const std::filesystem::path streamed =
      std::filesystem::path(argv[1]) /
      "plainroot-editor-large-document-range-stream-fixture.txt";
  const bool passed = run_contract(fixture, streamed) &&
                      run_incremental_save(fixture, saved) &&
                      run_local_index_repair(indexed);
  std::error_code error;
  std::filesystem::remove(fixture, error);
  if (error) {
    check(false, "remove UTF-8 fixture");
    return 1;
  }
  std::filesystem::remove(saved, error);
  if (error) {
    check(false, "remove Save As fixture");
    return 1;
  }
  std::filesystem::remove(indexed, error);
  if (error) {
    check(false, "remove local-index fixture");
    return 1;
  }
  std::filesystem::remove(streamed, error);
  if (error) {
    check(false, "remove range-stream fixture");
    return 1;
  }
  if (!passed)
    return 1;
  std::cout << "large-document editable source contract passed\n";
  return 0;
}
