#include "large_document_session_prototype.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::CompletionKind;
using plainroot::editor::prototype::LargeDocumentSession;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SessionUpdate;
using plainroot::editor::Selection;

bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

bool wait_for_update(LargeDocumentSession& session,
                     const std::function<bool()>& predicate) {
  const auto deadline = std::chrono::steady_clock::now() + 15s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update) && update.source_failed) return false;
    if (predicate()) return true;
    (void)session.wait_for_update(10ms);
  }
  return predicate();
}

std::string second_line(std::string_view text) {
  const std::size_t first = text.find('\n');
  if (first == std::string_view::npos) return {};
  const std::size_t second = text.find('\n', first + 1);
  if (second == std::string_view::npos) return std::string(text.substr(first + 1));
  return std::string(text.substr(first + 1, second - first - 1));
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const std::filesystem::path path =
      std::filesystem::path(argv[1]) / "large-document-line-window.txt";
  std::string long_line = "x";
  for (std::size_t index = 0; index < 10000; ++index) {
    long_line.append("\xf0\x9f\x8c\x8d");
    if (index % 256 == 0)
      long_line.push_back(static_cast<char>('a' + (index / 256) % 26));
  }
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << "prefix\n" << long_line << "\nfollowing row";
    if (!output.good()) return 1;
  }

  LargeDocumentSession session(path.string(), nullptr, nullptr);
  if (!check(session.start(), "start large-document session")) return 1;
  if (!check(wait_for_update(session, [&] {
               return session.viewport_ready() && !session.viewport_pending();
             }),
             "load the initial viewport"))
    return 1;
  const std::string initial = session.viewport_text();
  const std::size_t row_start = initial.find('\n') + 1;
  if (!check(second_line(initial) == "\xe2\x80\xa6",
             "oversized line starts as a bounded placeholder"))
    return 1;
  if (!check(!session.line_window_active_at(row_start),
             "placeholder is not treated as an editable line window"))
    return 1;

  session.set_selection({row_start, row_start});
  const RequestStatus first_window_request =
      session.navigate_line_window(row_start, 0);
  if (!check(first_window_request == RequestStatus::queued,
             "request the first bounded window of the long line")) {
    const auto selection = session.selection();
    std::cerr << "status=" << static_cast<unsigned>(first_window_request)
              << " viewport_pending=" << session.viewport_pending()
              << " viewport_editable=" << session.viewport_editable()
              << " line_window_active="
              << session.line_window_active_at(row_start)
              << " selection=" << selection.anchor << ',' << selection.cursor
              << " row_start=" << row_start << '\n';
    return 1;
  }
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) != "\xe2\x80\xa6";
             }),
             "materialize the first long-line window"))
    return 1;

  const std::string first_window = second_line(session.viewport_text());
  if (!check(!first_window.empty() &&
                 first_window.size() <=
                     LargeDocumentSession::kMaximumEditableLineBytes &&
                 long_line.starts_with(first_window),
             "first window is a UTF-8-safe prefix of the physical line"))
    return 1;
  const std::size_t stable_row_start = session.viewport_text().find('\n') + 1;
  if (!check(session.line_window_active_at(stable_row_start),
             "materialized long row is recognized as a line window"))
    return 1;
  session.set_selection({stable_row_start + first_window.size(),
                          stable_row_start + first_window.size()});
  if (!check(session.navigate_line_window(
                 stable_row_start + first_window.size(), 1) ==
                 RequestStatus::queued,
             "advance from the first to the second long-line window"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) != first_window;
             }),
             "materialize the second long-line window"))
    return 1;

  const std::string second_window = second_line(session.viewport_text());
  if (!check(!second_window.empty() &&
                 second_window.size() <=
                     LargeDocumentSession::kMaximumEditableLineBytes &&
                 long_line.substr(first_window.size()).starts_with(second_window),
             "second window follows the first without a UTF-8 gap"))
    return 1;

  const std::size_t next_row_start = session.viewport_text().find('\n') + 1;
  session.set_selection({next_row_start, next_row_start});
  if (!check(session.navigate_line_window(next_row_start, -1) ==
                 RequestStatus::queued,
             "navigate backward using a bounded overlap"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) != second_window;
             }),
             "materialize the preceding window"))
    return 1;
  const std::string previous_window = second_line(session.viewport_text());
  const std::size_t cursor = session.selection().cursor;
  if (!check(!previous_window.empty() &&
                 previous_window.size() <=
                     LargeDocumentSession::kMaximumEditableLineBytes &&
                 cursor >= next_row_start &&
                 cursor <= next_row_start + previous_window.size(),
             "backward navigation retains the same document cursor"))
    return 1;

  const std::string original_view = session.viewport_text();
  std::string edited = original_view;
  // Editing at the first visible byte must map to the current window's source
  // offset, not the beginning of the oversized physical line.
  std::size_t insertion = next_row_start;
  while (insertion < edited.size() &&
         (static_cast<unsigned char>(edited[insertion]) & 0xc0U) == 0x80U)
    ++insertion;
  edited.insert(insertion, "Z");
  if (!check(session.replace_view(edited, {insertion + 1, insertion + 1}) ==
                 RequestStatus::queued,
             "edit text inside the bounded long-line window"))
    return 1;
  bool edit_finished = false;
  bool edit_reported = false;
  SessionUpdate edit_update;
  const auto edit_deadline = std::chrono::steady_clock::now() + 15s;
  while (std::chrono::steady_clock::now() < edit_deadline) {
    SessionUpdate update;
    if (session.take_update(&update) && update.operation_finished) {
      edit_update = update;
      edit_reported = true;
    }
    if (!session.operation_pending() && !session.viewport_pending() &&
        session.dirty() && edit_reported && edit_update.operation_succeeded) {
      edit_finished = true;
      break;
    }
    (void)session.wait_for_update(10ms);
  }
  if (!edit_finished) {
    const auto progress = session.progress();
    std::cerr << "edit state: operation_pending=" << session.operation_pending()
              << " viewport_pending=" << session.viewport_pending()
              << " dirty=" << session.dirty()
              << " revision=" << session.revision()
              << " source_revision=" << progress.document_revision
              << " failed=" << progress.failed
              << " operation_reported=" << edit_reported
              << " operation_succeeded=" << edit_update.operation_succeeded
              << " edit_result=" << static_cast<int>(edit_update.edit_result)
              << " source_error=" << static_cast<int>(edit_update.source_error)
              << '\n';
  }
  if (!check(edit_finished, "complete the long-line edit"))
    return 1;
  std::string expected = edited;
  const std::size_t edited_row_end = expected.find('\n', next_row_start);
  std::string edited_window = expected.substr(
      next_row_start, edited_row_end - next_row_start);
  std::size_t retained_bytes = std::min<std::size_t>(
      edited_window.size(), LargeDocumentSession::kMaximumEditableLineBytes);
  while (retained_bytes > 0 && retained_bytes < edited_window.size() &&
         (static_cast<unsigned char>(edited_window[retained_bytes]) & 0xc0U) ==
             0x80U)
    --retained_bytes;
  expected.replace(next_row_start, edited_row_end - next_row_start,
                   edited_window.substr(0, retained_bytes));
  if (!check(session.viewport_text() == expected,
             "long-line edit returns the exact updated bounded viewport"))
    return 1;

  const auto wait_for_history = [&](CompletionKind operation,
                                    std::string_view expected_view) {
    bool operation_succeeded = false;
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    while (std::chrono::steady_clock::now() < deadline) {
      SessionUpdate update;
      if (session.take_update(&update)) {
        if (update.source_failed) return false;
        if (update.operation_finished && update.operation == operation) {
          if (!update.operation_succeeded) return false;
          operation_succeeded = true;
        }
      }
      if (operation_succeeded && !session.operation_pending() &&
          !session.viewport_pending() &&
          session.viewport_text() == expected_view)
        return true;
      (void)session.wait_for_update(10ms);
    }
    return false;
  };
  if (!check(session.undo() == RequestStatus::queued,
             "queue undo for a windowed oversized-line edit"))
    return 1;
  const bool undo_view_restored =
      wait_for_history(CompletionKind::undo, original_view);
  const Selection undo_selection = session.selection();
  if (!undo_view_restored ||
      !session.line_window_active_at(next_row_start) ||
      undo_selection.anchor != insertion ||
      undo_selection.cursor != insertion) {
    std::cerr << "undo state: view_restored=" << undo_view_restored
              << " window_active="
              << session.line_window_active_at(next_row_start)
              << " anchor=" << undo_selection.anchor
              << " cursor=" << undo_selection.cursor
              << " reindex_bytes="
              << session.progress().last_edit_reindex_bytes
              << " expected=" << insertion << '\n';
  }
  if (!check(undo_view_restored &&
                 session.line_window_active_at(next_row_start) &&
                 undo_selection.anchor == insertion &&
                 undo_selection.cursor == insertion &&
                 session.progress().last_edit_reindex_bytes == 0,
             "undo restores caret without rescanning the oversized line"))
    return 1;
  if (!check(session.redo() == RequestStatus::queued,
             "queue redo for a windowed oversized-line edit"))
    return 1;
  if (!check(wait_for_history(CompletionKind::redo, expected) &&
                 session.line_window_active_at(next_row_start) &&
                 session.selection().anchor == insertion + 1 &&
                 session.selection().cursor == insertion + 1 &&
                 session.progress().last_edit_reindex_bytes == 0,
             "redo restores caret without rescanning the oversized line"))
    return 1;

  session.stop();
  return 0;
}
