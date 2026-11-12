#include "large_document_source_prototype.hpp"
#include "large_document_session_prototype.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <utility>
#include <unistd.h>

namespace {
using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::LargeDocumentSession;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SessionUpdate;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;

constexpr std::uint64_t kDocumentBytes = 256ULL * 1024 * 1024;
constexpr std::size_t kChunkBytes = 64 * 1024;

struct FixtureFiles final {
  std::filesystem::path source;
  std::filesystem::path saved;
  std::filesystem::path selection_export;
  std::filesystem::path selection_cancel;
  std::filesystem::path unsupported_summary;
  std::filesystem::path reindexed_summary;

  ~FixtureFiles() {
    std::error_code ignored;
    std::filesystem::remove(source, ignored);
    std::filesystem::remove(saved, ignored);
    std::filesystem::remove(selection_export, ignored);
    std::filesystem::remove(selection_cancel, ignored);
    std::filesystem::remove(unsupported_summary, ignored);
    std::filesystem::remove(reindexed_summary, ignored);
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

bool write_non_ascii_oversized_line(const std::filesystem::path& path) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  std::array<char, LargeDocumentSource::kMaximumLineBytes + 1> prefix{};
  prefix.fill('x');
  output.write(prefix.data(), static_cast<std::streamsize>(prefix.size()));
  output.write("\xd8\xa7", 2);
  return static_cast<bool>(output);
}

bool write_short_two_line_file(const std::filesystem::path& path) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << "a\nb";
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

bool files_equal_bounded(const std::filesystem::path& left_path,
                         const std::filesystem::path& right_path) {
  std::ifstream left(left_path, std::ios::binary);
  std::ifstream right(right_path, std::ios::binary);
  if (!left || !right) return false;
  std::array<char, kChunkBytes> left_chunk{};
  std::array<char, kChunkBytes> right_chunk{};
  std::uint64_t compared_bytes = 0;
  while (true) {
    left.read(left_chunk.data(),
              static_cast<std::streamsize>(left_chunk.size()));
    right.read(right_chunk.data(),
               static_cast<std::streamsize>(right_chunk.size()));
    const std::streamsize left_count = left.gcount();
    const std::streamsize right_count = right.gcount();
    if (left_count != right_count) {
      std::cerr << "FAIL: selection export length differs at byte "
                << compared_bytes << " (source chunk=" << left_count
                << ", export chunk=" << right_count << ")\n";
      return false;
    }
    for (std::streamsize index = 0; index < left_count; ++index) {
      if (left_chunk[static_cast<std::size_t>(index)] !=
          right_chunk[static_cast<std::size_t>(index)]) {
        std::cerr << "FAIL: selection export first differs at byte "
                  << compared_bytes + static_cast<std::uint64_t>(index)
                  << " (source="
                  << static_cast<unsigned>(static_cast<unsigned char>(
                         left_chunk[static_cast<std::size_t>(index)]))
                  << ", export="
                  << static_cast<unsigned>(static_cast<unsigned char>(
                         right_chunk[static_cast<std::size_t>(index)]))
                  << ")\n";
        return false;
      }
    }
    if (left_count == 0) return left.eof() && right.eof();
    if (left.bad() || right.bad()) return false;
    compared_bytes += static_cast<std::uint64_t>(left_count);
  }
}

bool verify_large_document_selection_export(
    const std::filesystem::path& source_path,
    const std::filesystem::path& export_path,
    const std::filesystem::path& cancel_path) {
  LargeDocumentSession session(source_path.string(), nullptr, nullptr);
  if (!session.start()) {
    std::cerr << "FAIL: start the 256 MiB editor session for clipboard export\n";
    return false;
  }

  const auto index_deadline = std::chrono::steady_clock::now() + 120s;
  while (std::chrono::steady_clock::now() < index_deadline) {
    SessionUpdate update;
    if (session.take_update(&update) &&
        (update.source_failed || update.viewport_failed)) {
      session.stop();
      std::cerr << "FAIL: index the 256 MiB editor session for clipboard export\n";
      return false;
    }
    const auto progress = session.progress();
    if (progress.failed) {
      session.stop();
      std::cerr << "FAIL: large-document session source failed during indexing\n";
      return false;
    }
    if (progress.index_complete && session.viewport_ready() &&
        !session.viewport_pending())
      break;
    (void)session.wait_for_update(10ms);
  }

  const auto progress = session.progress();
  if (!progress.index_complete || !progress.size_known ||
      progress.source_size_bytes != kDocumentBytes + 1 ||
      !session.viewport_ready() || session.viewport_pending()) {
    session.stop();
    std::cerr << "FAIL: the 256 MiB editor session did not become ready\n";
    return false;
  }

  plainroot::editor::prototype::DocumentSelection selection;
  if (!session.select_all() || !session.document_selection_is_all() ||
      !session.document_selection(&selection) || selection.anchor != 0 ||
      selection.cursor != progress.source_size_bytes) {
    session.stop();
    std::cerr << "FAIL: select-all did not cover the complete large document\n";
    return false;
  }
  const auto retained = session.memory_profile();
  if (retained.total_capacity_bytes() >= 2U * 1024U * 1024U) {
    session.stop();
    std::cerr << "FAIL: large-document session retained "
              << retained.total_capacity_bytes()
              << " bytes before clipboard streaming\n";
    return false;
  }

  std::error_code ignored;
  std::filesystem::remove(export_path, ignored);
  const int export_fd =
      open(export_path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (export_fd < 0) {
    session.stop();
    std::cerr << "FAIL: create the large-document clipboard spool file\n";
    return false;
  }

  std::uint64_t exported_size = 0;
  if (session.stream_document_selection(export_fd, &exported_size) !=
          RequestStatus::queued ||
      exported_size != progress.source_size_bytes || !session.stream_pending()) {
    close(export_fd);
    session.stop();
    std::cerr << "FAIL: queue the select-all clipboard stream\n";
    return false;
  }

  bool stream_finished = false;
  bool stream_succeeded = false;
  std::uint64_t stream_bytes_written = 0;
  const auto stream_deadline = std::chrono::steady_clock::now() + 120s;
  while (std::chrono::steady_clock::now() < stream_deadline) {
    SessionUpdate update;
    if (session.take_update(&update)) {
      if (update.source_failed) break;
      if (update.stream_finished) {
        stream_finished = true;
        stream_succeeded = update.stream_succeeded;
        stream_bytes_written = update.stream_bytes_written;
        break;
      }
    }
    (void)session.wait_for_update(10ms);
  }
  const int close_result = close(export_fd);
  const bool byte_exact = close_result == 0 &&
                          files_equal_bounded(source_path, export_path);
  std::filesystem::remove(export_path, ignored);
  if (!stream_finished || !stream_succeeded ||
      stream_bytes_written != progress.source_size_bytes || !byte_exact ||
      session.stream_pending()) {
    std::cerr << "FAIL: select-all clipboard export did not preserve all "
                 "large-file bytes\n";
    session.stop();
    return false;
  }

  std::filesystem::remove(cancel_path, ignored);
  const int cancel_fd =
      open(cancel_path.c_str(),
           O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_SYNC, 0600);
  if (cancel_fd < 0) {
    session.stop();
    std::cerr << "FAIL: create the large-document cancellation spool file\n";
    return false;
  }

  exported_size = 0;
  if (session.stream_document_selection(cancel_fd, &exported_size) !=
          RequestStatus::queued ||
      exported_size != progress.source_size_bytes || !session.stream_pending()) {
    close(cancel_fd);
    session.stop();
    std::cerr << "FAIL: queue the cancellable select-all stream\n";
    return false;
  }

  const auto wait_for_partial_output = [&](int fd) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < deadline) {
      struct stat info {};
      if (fstat(fd, &info) < 0) return false;
      if (info.st_size > 0 && static_cast<std::uint64_t>(info.st_size) <
                                   progress.source_size_bytes)
        return true;
      std::this_thread::sleep_for(100us);
    }
    return false;
  };

  const bool cancellation_accepted =
      wait_for_partial_output(cancel_fd) && session.cancel_stream();
  bool cancellation_finished = false;
  bool cancellation_succeeded = true;
  std::uint64_t cancelled_bytes_written = 0;
  const auto cancellation_deadline = std::chrono::steady_clock::now() + 10s;
  while (cancellation_accepted &&
         std::chrono::steady_clock::now() < cancellation_deadline) {
    SessionUpdate update;
    if (session.take_update(&update)) {
      if (update.stream_finished) {
        cancellation_finished = true;
        cancellation_succeeded = update.stream_succeeded;
        cancelled_bytes_written = update.stream_bytes_written;
        break;
      }
      if (update.source_failed) break;
    }
    (void)session.wait_for_update(10ms);
  }

  struct stat cancelled_info {};
  const bool partial_copy_cancelled =
      fstat(cancel_fd, &cancelled_info) == 0 && cancelled_info.st_size > 0 &&
      static_cast<std::uint64_t>(cancelled_info.st_size) <
          progress.source_size_bytes;
  const int cancel_close_result = close(cancel_fd);
  std::filesystem::remove(cancel_path, ignored);
  if (!cancellation_accepted || !cancellation_finished ||
      cancellation_succeeded || cancelled_bytes_written == 0 ||
      cancelled_bytes_written >= progress.source_size_bytes ||
      !partial_copy_cancelled || session.stream_pending() ||
      cancel_close_result != 0) {
    session.stop();
    std::cerr << "FAIL: cancel_stream did not stop an active range transfer\n";
    return false;
  }

  const int stop_fd =
      open(cancel_path.c_str(),
           O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_SYNC, 0600);
  if (stop_fd < 0 ||
      session.stream_document_selection(stop_fd, &exported_size) !=
          RequestStatus::queued ||
      exported_size != progress.source_size_bytes || !session.stream_pending() ||
      !wait_for_partial_output(stop_fd)) {
    if (stop_fd >= 0) close(stop_fd);
    session.stop();
    std::filesystem::remove(cancel_path, ignored);
    std::cerr << "FAIL: start an active stream for session shutdown\n";
    return false;
  }

  session.stop();
  struct stat stopped_info {};
  const bool partial_copy_stopped =
      fstat(stop_fd, &stopped_info) == 0 && stopped_info.st_size > 0 &&
      static_cast<std::uint64_t>(stopped_info.st_size) <
          progress.source_size_bytes;
  const int stop_close_result = close(stop_fd);
  std::filesystem::remove(cancel_path, ignored);
  if (!partial_copy_stopped || stop_close_result != 0) {
    std::cerr << "FAIL: session shutdown did not cancel its active "
                 "range transfer\n";
    return false;
  }
  return true;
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
      build_dir / "plainroot-editor-single-line-256m-saved.txt",
      build_dir / "plainroot-editor-single-line-256m-selection-export.txt",
      build_dir / "plainroot-editor-single-line-256m-selection-cancel.txt",
      build_dir / "plainroot-editor-single-line-summary-unsupported.txt",
      build_dir / "plainroot-editor-single-line-summary-reindexed.txt"};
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
                 indexed.lines[0].utf8.empty() &&
                 indexed.lines[0].paragraph_summary.kind ==
                     plainroot::editor::prototype::ParagraphSummaryKind::
                         simple_ltr_ascii &&
                 indexed.lines[0].paragraph_summary.contains_ascii('x') &&
                 !indexed.lines[0].paragraph_summary.contains_ascii('y'),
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
  if (!check(!window.lines[0].shaping_context_is_complete_paragraph &&
                 window.lines[0].shaping_context_utf8.size() <= 160U * 1024U,
             "oversized paragraph context stays bounded and marked partial"))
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
                 edited.lines[0].paragraph_summary.kind ==
                     plainroot::editor::prototype::ParagraphSummaryKind::
                         simple_ltr_ascii &&
                 edited.lines[0].paragraph_summary.contains_ascii('y') &&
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
  ok &= check(
      verify_large_document_selection_export(
          files.saved, files.selection_export, files.selection_cancel),
      "selection export is exact and can be cancelled or stopped");

  ok &= check(write_non_ascii_oversized_line(files.unsupported_summary),
              "write a long paragraph outside the simple ASCII profile");
  LargeDocumentSource unsupported(files.unsupported_summary.string());
  if (!check(unsupported.start(), "start the non-ASCII source")) return 1;
  if (!check(unsupported.wait_for_index(10s),
             "index the non-ASCII oversized paragraph"))
    return 1;
  request_id = 0;
  if (!check(unsupported.request_lines(1, 1, 1, &request_id) ==
                 RequestStatus::queued,
             "queue a viewport for the non-ASCII paragraph"))
    return 1;
  ViewCompletion unsupported_view;
  if (!check(await_request(unsupported, request_id, &unsupported_view),
             "receive the non-ASCII paragraph summary"))
    return 1;
  ok &= check(unsupported_view.error == SourceError::none &&
                  unsupported_view.lines.size() == 1 &&
                  unsupported_view.lines[0].paragraph_summary.kind ==
                      plainroot::editor::prototype::ParagraphSummaryKind::
                          unsupported,
              "non-ASCII long paragraphs stay on the explicit fallback path");
  unsupported.stop();

  ok &= check(write_short_two_line_file(files.reindexed_summary),
              "write a short source for summary reindex coverage");
  LargeDocumentSource reindexed(files.reindexed_summary.string());
  if (!check(reindexed.start(), "start the reindex summary source")) return 1;
  if (!check(reindexed.wait_for_index(10s),
             "index the initial short source"))
    return 1;
  const std::string expanded_line(7 * 1024, 'a');
  request_id = 0;
  if (!check(reindexed.request_replace(2, 1, expanded_line, 1, &request_id,
                                      2, 1) == RequestStatus::queued,
             "expand a short line into an oversized paragraph"))
    return 1;
  ViewCompletion reindexed_view;
  if (!check(await_request(reindexed, request_id, &reindexed_view),
             "receive the reindexed oversized paragraph"))
    return 1;
  ok &= check(reindexed_view.error == SourceError::none &&
                  reindexed_view.lines.size() == 1 &&
                  reindexed_view.lines[0].oversized &&
                  reindexed_view.lines[0].byte_length == expanded_line.size() &&
                  reindexed_view.lines[0].paragraph_summary.kind ==
                      plainroot::editor::prototype::ParagraphSummaryKind::
                          simple_ltr_ascii &&
                  reindexed_view.lines[0].paragraph_summary.contains_ascii('a'),
              "edit reindex builds summaries for new oversized paragraphs");
  reindexed.stop();

  if (ok)
    std::cout << "large-document 256 MiB single-line checks passed\n";
  return ok ? 0 : 1;
}
