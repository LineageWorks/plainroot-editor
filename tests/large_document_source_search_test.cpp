#include "large_document_source_prototype.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <unistd.h>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::CompletionKind;
using plainroot::editor::prototype::EditResult;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;

bool check(bool condition, std::string_view message) {
  if (condition) return true;
  std::cerr << "FAIL: " << message << '\n';
  return false;
}

bool await_request(LargeDocumentSource &source, std::uint64_t request_id,
                   ViewCompletion *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 10s;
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

bool find(LargeDocumentSource &source, std::string_view needle,
          std::uint64_t from, std::uint64_t from_line,
          std::uint64_t revision,
          ViewCompletion *result) {
  std::uint64_t request_id = 0;
  return source.request_find_next(needle, from, from_line, revision,
                                 &request_id) == RequestStatus::queued &&
         await_request(source, request_id, result);
}

bool run(const std::filesystem::path &path) {
  const std::size_t cross_offset = 64 * 1024 - 3;
  std::string document = "first\r\n";
  document.append(cross_offset - document.size(), 'x');
  document += "cross-boundary\r\nsecond needle\rthird needle\r\n";
  document += "Arabic: \xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7\n";
  document += "tail needle\n";
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output ||
        !output.write(document.data(),
                      static_cast<std::streamsize>(document.size())))
      return check(false, "write search fixture");
  }

  LargeDocumentSource source(path.string());
  if (!check(source.start(), "start search source")) return false;
  const auto initial = source.progress();
  ViewCompletion completion;
  if (!check(find(source, "cross-boundary", 0, 1, 1, &completion),
             "search across the reader chunk boundary") ||
      !check(completion.kind == CompletionKind::find_next &&
                 completion.error == SourceError::none &&
                 completion.match_found &&
                 completion.match_start == cross_offset &&
                 completion.match_end == cross_offset + 14 &&
                 completion.match_line == 2 &&
                 completion.document_revision == initial.document_revision,
             "chunk-boundary match has its exact source range and line"))
    return false;

  const auto second = document.find("second needle");
  const auto third = document.find("third needle");
  if (!check(second != std::string::npos && third != std::string::npos,
             "find test offsets in fixture"))
    return false;
  if (!check(find(source, "needle", second, 3, 1, &completion),
             "find the first match from the requested offset") ||
      !check(completion.match_found && completion.match_start == second + 7 &&
                 completion.match_line == 3,
             "first forward match has the correct offset and CRLF line"))
    return false;
  const std::string_view arabic("\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7");
  const auto arabic_offset = document.find(arabic);
  if (!check(find(source, arabic, 0, 1, 1, &completion),
             "search exact UTF-8 text") ||
      !check(completion.match_found &&
                 completion.match_start == arabic_offset &&
                 completion.match_line == 5,
             "UTF-8 match retains its source bytes and line number"))
    return false;
  const auto tail = document.find("tail needle");
  if (!check(tail != std::string::npos, "find test offset in final line") ||
      !check(find(source, "needle", tail, 6, 1, &completion),
             "search a nearby match in the forward range") ||
      !check(completion.match_found && completion.match_start == tail + 5 &&
                 completion.match_line == 6 &&
                 completion.search_bytes_scanned == 11,
             "forward search starts at the requested byte and line"))
    return false;

  if (!check(find(source, "needle", tail + 11, 6, 1, &completion),
             "wrap from the end of the final matching line") ||
      !check(completion.match_found && completion.match_start == second + 7 &&
                 completion.match_line == 3,
             "wrapped search returns the earliest match before the cursor"))
    return false;

  if (!check(find(source, "not present", 0, 1, 1, &completion),
             "complete a search with no matches") ||
      !check(!completion.match_found && completion.error == SourceError::none,
             "no match is distinct from a source failure"))
    return false;

  if (!check(source.wait_for_index(10s), "finish indexing before edit"))
    return false;
  std::uint64_t edit_id = 0;
  if (!check(source.request_replace(second, 6, "changed", 1, &edit_id) ==
                 RequestStatus::queued &&
                 await_request(source, edit_id, &completion),
             "replace source text before searching the edited document") ||
      !check(completion.kind == CompletionKind::edit &&
                 completion.edit.result == EditResult::applied &&
                 completion.edit.document_revision == 2,
             "source edit advances the document revision"))
    return false;
  if (!check(find(source, "changed needle", 0, 1, 2, &completion),
             "search the edited piece table") ||
      !check(completion.match_found && completion.match_start == second &&
                 completion.match_line == 3,
             "search reads the current edited document, not just its source"))
    return false;
  if (!check(find(source, "second needle", 0, 1, 2, &completion),
             "search removed source text after the edit") ||
      !check(!completion.match_found,
             "search does not return bytes removed from the current document"))
    return false;

  std::uint64_t invalid_id = 0;
  return check(source.request_find_next("", 0, 1, 2, &invalid_id) ==
                   RequestStatus::invalid_argument,
               "reject an empty search query");
}

bool run_cancellation(const std::filesystem::path &path) {
  constexpr std::uint64_t kDocumentBytes = 32 * 1024 * 1024;
  const std::string block(64 * 1024, 'x');
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) return check(false, "create cancellation fixture");
    for (std::uint64_t written = 0; written < kDocumentBytes;
         written += block.size()) {
      if (!output.write(block.data(),
                        static_cast<std::streamsize>(block.size())))
        return check(false, "write cancellation fixture");
    }
  }

  LargeDocumentSource source(path.string());
  if (!check(source.start(), "start cancellation source")) return false;
  std::uint64_t request_id = 0;
  if (!check(source.request_find_next("not-present", 0, 1, 1, &request_id) ==
                 RequestStatus::queued,
             "queue cancellable full-document search"))
    return false;

  const auto deadline = std::chrono::steady_clock::now() + 10s;
  bool search_progressed = false;
  while (std::chrono::steady_clock::now() < deadline) {
    const auto progress = source.progress();
    if (progress.search_active && progress.search_bytes_total == kDocumentBytes &&
        progress.search_bytes_scanned >= 1024 * 1024) {
      search_progressed = true;
      break;
    }
    std::this_thread::sleep_for(1ms);
  }
  if (!check(search_progressed, "observe active search progress") ||
      !check(source.cancel_find_next(request_id),
             "cancel active full-document search"))
    return false;

  ViewCompletion completion;
  if (!check(await_request(source, request_id, &completion),
             "receive cancelled search completion") ||
      !check(completion.kind == CompletionKind::find_next &&
                 completion.error == SourceError::cancelled &&
                 completion.search_bytes_scanned >= 1024 * 1024 &&
                 completion.search_bytes_scanned < kDocumentBytes,
             "cancelled search reports bounded partial progress"))
    return false;

  const auto progress = source.progress();
  return check(!progress.search_active &&
                   progress.search_bytes_scanned ==
                       completion.search_bytes_scanned,
               "search progress becomes inactive after cancellation");
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "usage: large-document-source-search-test BUILD_DIR\n";
    return 2;
  }
  const std::string suffix = std::to_string(::getpid());
  const auto build_dir = std::filesystem::path(argv[1]);
  const auto path = build_dir /
                    ("large-document-source-search-" + suffix + ".txt");
  const auto cancellation_path =
      build_dir / ("large-document-source-search-cancel-" + suffix + ".txt");
  const bool success = run(path) && run_cancellation(cancellation_path);
  std::error_code ignored;
  std::filesystem::remove(path, ignored);
  std::filesystem::remove(cancellation_path, ignored);
  return success ? 0 : 1;
}
