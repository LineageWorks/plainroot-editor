#include "large_document_session_prototype.hpp"
#include "large_document_profile.hpp"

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
using plainroot::editor::prototype::LargeDocumentSession;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SessionUpdate;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;
using plainroot::editor::prototype::kLargeDocumentDefaultOpenLimitBytes;

constexpr std::string_view kRtlStrongPrefix = "\xd7\x90";

bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

bool starts_with_rtl_then_l(std::string_view text) {
  return text.starts_with(kRtlStrongPrefix) &&
         std::all_of(text.begin() + 2, text.end(),
                     [](char value) { return value == 'L'; });
}

bool make_fixture(const std::filesystem::path &path) {
  constexpr std::uint64_t kLongLineBytes = 256ULL * 1024 * 1024;
  constexpr std::size_t kInitialWindowBytes =
      LargeDocumentSession::kMaximumEditableLineBytes;
  std::array<char, 64 * 1024> chunk{};
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  for (std::uint64_t written = 0; written < kLongLineBytes;) {
    chunk.fill('M');
    // Every interior scan boundary splits a UTF-8 character. The window near
    // the start must be usable from the validated prefix of the current row.
    if (written != 0)
      chunk.front() = kRtlStrongPrefix.back();
    if (written + chunk.size() < kLongLineBytes)
      chunk.back() = kRtlStrongPrefix.front();
    if (written == 0) {
      std::fill_n(chunk.begin(), kInitialWindowBytes, 'L');
      std::copy(kRtlStrongPrefix.begin(), kRtlStrongPrefix.end(),
                chunk.begin());
    }
    const auto count = static_cast<std::streamsize>(
        std::min<std::uint64_t>(chunk.size(), kLongLineBytes - written));
    output.write(chunk.data(), count);
    if (!output) return false;
    written += static_cast<std::uint64_t>(count);
  }
  return true;
}

bool file_contains_inserted_byte(const std::filesystem::path &path,
                                 std::uint64_t offset, char inserted) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return false;
  input.seekg(static_cast<std::streamoff>(offset));
  char value = 0;
  input.get(value);
  return input && value == inserted;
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

bool wait_for_save(LargeDocumentSession &session, SessionUpdate *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 30s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update)) {
      if (update.source_failed || update.viewport_failed) return false;
      if (update.save_finished) {
        *result = update;
        return true;
      }
    }
    (void)session.wait_for_update(10ms);
  }
  return false;
}

template <typename Predicate>
bool wait_for_session(LargeDocumentSession &session, Predicate predicate,
                      std::chrono::seconds timeout = 30s) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update)) {
      if (update.source_failed || update.viewport_failed) {
        std::cerr << "session failure source=" << update.source_failed
                  << " viewport=" << update.viewport_failed
                  << " error=" << static_cast<int>(update.source_error)
                  << "\n";
        return false;
      }
    }
    if (predicate()) return true;
    (void)session.wait_for_update(10ms);
  }
  const bool ready = predicate();
  if (!ready) {
    const auto progress = session.progress();
    std::cerr << "session wait timeout index_complete="
              << progress.index_complete
              << " bytes_scanned=" << progress.bytes_scanned
              << " viewport_pending=" << session.viewport_pending()
              << " viewport_bytes=" << session.viewport_text().size()
              << "\n";
  }
  return ready;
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

  {
    const std::filesystem::path oversize_path = fixture.string() + ".oversize";
    std::ofstream oversize(oversize_path, std::ios::binary | std::ios::trunc);
    oversize.close();
    std::error_code resize_error;
    std::filesystem::resize_file(
        oversize_path, kLargeDocumentDefaultOpenLimitBytes + 1, resize_error);
    if (!check(!resize_error, "create a fixture one byte above the default limit"))
      return 1;

    LargeDocumentSource limited_source(
        oversize_path.string(), nullptr, nullptr,
        LargeDocumentSource::kDefaultBidiVisualIndexLimitBytes, {}, "und",
        kLargeDocumentDefaultOpenLimitBytes);
    if (!check(limited_source.start(), "start the size-limited source"))
      return 1;
    const bool finished = limited_source.wait_for_index(30s);
    const auto progress = limited_source.progress();
    if (!check(finished && !progress.index_complete && progress.failed &&
                   progress.bytes_scanned == 0 &&
                   progress.error == SourceError::result_too_large,
               "reject the oversized open before indexing"))
      return 1;
  }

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
                    placeholder->lines.front().oversized &&
                    placeholder->lines.front()
                            .paragraph_summary.base_direction ==
                        plainroot::editor::prototype::
                            kParagraphDirectionRtl,
                "return an in-progress oversized-line placeholder with its "
                "known RTL paragraph direction");
    ok &= check(window != nullptr && window->error == SourceError::none &&
                    !window->index_complete && window->lines.size() == 1 &&
                    window->lines.front().windowed &&
                    window->lines.front()
                            .paragraph_summary.base_direction ==
                        plainroot::editor::prototype::
                            kParagraphDirectionRtl &&
                    window->lines.front().utf8.size() <=
                        LargeDocumentSource::kMaximumLineBytes &&
                    starts_with_rtl_then_l(window->lines.front().utf8),
                "return the first bounded line window before index completion");
    if (edit == nullptr || edit->error != SourceError::none ||
        edit->edit.result != EditResult::applied ||
        edit->edit.document_revision != 2 || edit->edit.line_count_exact) {
      std::cerr << "partial-index edit diagnostics completion="
                << (edit != nullptr)
                << " error="
                << (edit == nullptr ? -1 : static_cast<int>(edit->error))
                << " result="
                << (edit == nullptr ? -1
                                    : static_cast<int>(edit->edit.result))
                << " revision="
                << (edit == nullptr ? 0 : edit->edit.document_revision)
                << " line_count="
                << (edit == nullptr ? 0 : edit->edit.line_count)
                << " exact="
                << (edit == nullptr ? 0 : edit->edit.line_count_exact)
                << " index_complete=" << source.progress().index_complete
                << " bytes_scanned=" << source.progress().bytes_scanned
                << "\n";
    }
    ok &= check(edit != nullptr && edit->error == SourceError::none &&
                    edit->edit.result == EditResult::applied &&
                    edit->edit.document_revision == 2 &&
                    !edit->edit.line_count_exact,
                "apply an edit to the long line while its index is partial");
    source.stop();
  }

  {
    const std::filesystem::path save_path = fixture.string() + ".early-save";
    std::error_code ignored;
    std::filesystem::remove(save_path, ignored);
    LargeDocumentSession session(
        fixture.string(), nullptr, nullptr,
        LargeDocumentSource::kDefaultBidiVisualIndexLimitBytes, {}, "und",
        kLargeDocumentDefaultOpenLimitBytes);
    ok &= check(session.start(), "start the large-document session");
    ok &= check(wait_for_session(session, [&session] {
                  return session.viewport_ready() &&
                         !session.viewport_pending();
                }),
                "show the initial viewport without waiting for line indexing");
    ok &= check(!session.progress().index_complete &&
                    session.viewport_text() == "\xe2\x80\xa6",
                "keep the oversized-line placeholder interactive while indexing");

    session.set_selection({0, 0});
    ok &= check(session.navigate_line_window(0, 0) == RequestStatus::queued,
                "request the first line window through the editor session");
    ok &= check(wait_for_session(session, [&session] {
                  return session.line_window_active_at(0) &&
                         !session.viewport_pending();
                }),
                "activate the first line window through the editor session");
    ok &= check(!session.progress().index_complete &&
                    session.viewport_text().size() ==
                        LargeDocumentSession::kMaximumEditableLineBytes &&
                    starts_with_rtl_then_l(session.viewport_text()),
                "show the bounded first window before line indexing completes");

    const std::string first_window = session.viewport_text();
    const std::size_t first_window_end = first_window.size();
    session.set_selection({first_window_end, first_window_end});
    const RequestStatus next_window_status =
        session.navigate_line_window(first_window_end, 1);
    ok &= check(!session.progress().index_complete &&
                    next_window_status == RequestStatus::queued,
                "request the next bounded window before line indexing completes");
    const bool next_window_loaded = wait_for_session(
        session, [&session, &first_window] {
                  return session.line_window_active_at(0) &&
                         !session.viewport_pending() &&
                         session.viewport_text() != first_window;
                }, 5s);
    if (!next_window_loaded) {
      const auto progress = session.progress();
      std::cerr << "next-window diagnostics status="
                << static_cast<int>(next_window_status)
                << " active=" << session.line_window_active_at(0)
                << " pending=" << session.viewport_pending()
                << " cursor=" << session.selection().cursor
                << " index_complete=" << progress.index_complete
                << " text_first="
                << (session.viewport_text().empty()
                        ? '?'
                        : session.viewport_text().front())
                << " text_last="
                << (session.viewport_text().empty()
                        ? '?'
                        : session.viewport_text().back())
                << "\n";
    }
    ok &= check(next_window_loaded,
                "load the next bounded window while line indexing is partial");
    ok &= check(!session.progress().index_complete &&
                    session.viewport_text().size() ==
                        LargeDocumentSession::kMaximumEditableLineBytes &&
                    session.viewport_text().find('M') != std::string::npos &&
                    session.selection().cursor < 4,
                "show later long-line content before full indexing completes");

    const std::string second_window = session.viewport_text();
    std::string edited_view = session.viewport_text();
    edited_view.insert(100, "X");
    edited_view.resize(LargeDocumentSession::kMaximumEditableLineBytes);
    session.set_selection({100, 100});
    const std::uint64_t scanned_before_edit =
        session.progress().bytes_scanned;
    ok &= check(!session.progress().index_complete,
                "begin the session edit while line indexing is partial");
    ok &= check(session.replace_view(edited_view, {101, 101}) ==
                    RequestStatus::queued,
                "queue an edit through the session's bounded line window");
    ok &= check(wait_for_session(session, [&session, &edited_view] {
                  return session.dirty() && !session.operation_pending() &&
                         session.viewport_text() == edited_view;
                }),
                "complete the edit while the session's line index is partial");
    ok &= check(session.progress().bytes_scanned >= scanned_before_edit,
                "preserve scan progress after editing the current long line");

    ok &= check(!session.progress().index_complete,
                "begin undo and redo while the line index is partial");
    const std::uint64_t scanned_before_undo =
        session.progress().bytes_scanned;
    ok &= check(session.undo() == RequestStatus::queued,
                "queue undo for the partial-index line-window edit");
    ok &= check(wait_for_session(session, [&session, &second_window] {
                  return !session.operation_pending() &&
                         !session.viewport_pending() &&
                         session.line_window_active_at(100) &&
                         session.viewport_text() == second_window;
                }),
                "undo without losing the active window during indexing");
    ok &= check(!session.progress().index_complete,
                "complete undo before the long-line index finishes");
    ok &= check(session.progress().bytes_scanned >= scanned_before_undo,
                "preserve scan progress after undoing the current line edit");
    // The fixed-size viewport edit replaces one byte in place, so undo keeps
    // the caret at the same document offset.
    ok &= check(session.selection().cursor == 101,
                "undo keeps the caret at the replaced byte in the active window");

    const std::uint64_t scanned_before_redo =
        session.progress().bytes_scanned;
    ok &= check(session.redo() == RequestStatus::queued,
                "queue redo for the partial-index line-window edit");
    ok &= check(wait_for_session(session, [&session, &edited_view] {
                  return !session.operation_pending() &&
                         !session.viewport_pending() &&
                         session.line_window_active_at(100) &&
                         session.viewport_text() == edited_view;
                }),
                "redo without losing the active window during indexing");
    ok &= check(!session.progress().index_complete,
                "complete redo before the long-line index finishes");
    ok &= check(session.progress().bytes_scanned >= scanned_before_redo,
                "preserve scan progress after redoing the current line edit");
    ok &= check(session.selection().cursor == 101,
                "redo restores the caret in the active line window");

    ok &= check(!session.progress().index_complete && session.dirty(),
                "start the save while the edited document index is partial");
    const std::uint64_t scanned_before_save =
        session.progress().bytes_scanned;
    ok &= check(session.save_as(save_path.string()) == RequestStatus::queued,
                "queue a snapshot save before the line index completes");
    SessionUpdate saved;
    const bool save_finished = wait_for_save(session, &saved);
    if (!save_finished || !saved.operation_succeeded) {
      std::cerr << "save diagnostics finished=" << save_finished
                << " succeeded=" << saved.operation_succeeded
                << " result=" << static_cast<int>(saved.save_result)
                << " pending=" << session.save_pending()
                << " dirty=" << session.dirty()
                << " index_complete=" << session.progress().index_complete
                << " bytes_scanned=" << session.progress().bytes_scanned
                << '\n';
    }
    ok &= check(save_finished && saved.operation_succeeded &&
                    !session.save_pending() && !session.dirty(),
                "finish saving without waiting for complete line indexing");
    ok &= check(!session.progress().index_complete &&
                    session.progress().bytes_scanned >= scanned_before_save,
                "resume the partial line scan after completing the save");
    std::error_code file_error;
    const std::uint64_t saved_size = std::filesystem::file_size(
        save_path, file_error);
    ok &= check(!file_error && saved_size == 256ULL * 1024 * 1024 &&
                    file_contains_inserted_byte(
                        save_path,
                        LargeDocumentSession::kMaximumEditableLineBytes + 100,
                        'X'),
                "save the edited snapshot exactly while indexing is partial");

    ok &= check(wait_for_session(session, [&session] {
                  return session.progress().index_complete &&
                         !session.viewport_pending();
                }),
                "finish indexing while keeping the active line window settled");
    ok &= check(session.line_window_active_at(100) &&
                    session.viewport_text() == edited_view &&
                    session.selection().cursor == 101,
                "index completion preserves the edited window and caret");
  }

  std::error_code ignored;
  std::filesystem::remove(fixture, ignored);
  std::filesystem::remove(fixture.string() + ".early-save", ignored);
  return ok ? 0 : 1;
}
