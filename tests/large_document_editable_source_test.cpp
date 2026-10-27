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

bool run_contract(const std::filesystem::path &fixture) {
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

  source.stop();
  return true;
}
} // namespace

int main(int argc, char **argv) {
  if (argc != 2)
    return check(false, "expected the Meson build directory argument") ? 0 : 1;

  const std::filesystem::path fixture =
      std::filesystem::path(argv[1]) /
      "plainroot-editor-large-document-editable-source-fixture.txt";
  const bool passed = run_contract(fixture);
  std::error_code error;
  std::filesystem::remove(fixture, error);
  if (error) {
    check(false, "remove UTF-8 fixture");
    return 1;
  }
  if (!passed)
    return 1;
  std::cout << "large-document editable source contract passed\n";
  return 0;
}
