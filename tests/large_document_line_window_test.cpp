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
using plainroot::editor::prototype::DocumentSelection;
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

std::size_t codepoint_length(std::string_view text, std::size_t offset) {
  if (offset >= text.size()) return 0;
  const auto lead = static_cast<unsigned char>(text[offset]);
  if ((lead & 0xe0U) == 0xc0U) return 2;
  if ((lead & 0xf0U) == 0xe0U) return 3;
  if ((lead & 0xf8U) == 0xf0U) return 4;
  return 1;
}

std::size_t previous_codepoint_length(std::string_view text,
                                      std::size_t offset) {
  if (offset == 0 || offset > text.size()) return 0;
  std::size_t start = offset - 1;
  while (start > 0 &&
         (static_cast<unsigned char>(text[start]) & 0xc0U) == 0x80U)
    --start;
  return offset - start;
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
  DocumentSelection initial_line_selection;
  if (!check(session.document_selection(&initial_line_selection),
             "map the long-line placeholder to its document offset"))
    return 1;
  const std::uint64_t physical_line_start = initial_line_selection.anchor;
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

  const std::size_t second_window_start =
      session.viewport_text().find('\n') + 1;
  const std::size_t second_window_end =
      second_window_start + second_window.size();
  session.set_selection({second_window_start + 32, second_window_end});
  DocumentSelection selection_before_forward;
  if (!check(session.document_selection(&selection_before_forward),
             "track the long-line selection in document byte offsets"))
    return 1;
  const std::size_t forward_offset = static_cast<std::size_t>(
      selection_before_forward.cursor - physical_line_start);
  const std::size_t forward_step = codepoint_length(long_line, forward_offset);
  if (!check(forward_step != 0 &&
                 session.navigate_line_window(second_window_end, 1, true) ==
                     RequestStatus::queued,
             "extend a selection across the forward window boundary"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) != second_window;
             }),
             "load the next window for the extended selection"))
    return 1;
  DocumentSelection selection_after_forward;
  const std::size_t forward_view_start =
      session.viewport_text().find('\n') + 1;
  const Selection forward_view_selection = session.selection();
  if (!check(session.document_selection(&selection_after_forward) &&
                 selection_after_forward.anchor ==
                     selection_before_forward.anchor &&
                 selection_after_forward.cursor ==
                     selection_before_forward.cursor + forward_step &&
                 forward_view_selection.anchor == forward_view_start &&
                 forward_view_selection.cursor ==
                     forward_view_start + forward_step &&
                 session.selection_extends_past_viewport(),
             "retain the absolute anchor and expose the visible selected bytes"))
    return 1;
  std::string unsafe_partial_edit = session.viewport_text();
  unsafe_partial_edit.replace(forward_view_start, 4, "YYYY");
  if (!check(session.replace_view(unsafe_partial_edit,
                                  {forward_view_start + 4,
                                   forward_view_start + 4}) ==
                 RequestStatus::invalid_argument,
             "reject a partial edit of a selection extending offscreen"))
    return 1;

  const std::size_t third_window_start = forward_view_start;
  session.set_selection({third_window_start + 10, third_window_start});
  DocumentSelection selection_before_backward;
  if (!check(session.document_selection(&selection_before_backward),
             "track a reverse selection at the window start"))
    return 1;
  const std::size_t backward_offset = static_cast<std::size_t>(
      selection_before_backward.cursor - physical_line_start);
  const std::size_t backward_step =
      previous_codepoint_length(long_line, backward_offset);
  if (!check(backward_step != 0 &&
                 session.navigate_line_window(third_window_start, -1, true) ==
                     RequestStatus::queued,
             "extend a selection across the backward window boundary"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) == second_window;
             }),
             "load the previous window for the extended selection"))
    return 1;
  DocumentSelection selection_after_backward;
  if (!check(session.document_selection(&selection_after_backward) &&
                 selection_after_backward.anchor ==
                     selection_before_backward.anchor &&
                 selection_after_backward.cursor ==
                     selection_before_backward.cursor - backward_step &&
                 session.selection_extends_past_viewport(),
             "retain the absolute anchor after reverse window selection"))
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

  const std::string before_range_edit = session.viewport_text();
  const std::size_t range_view_start = before_range_edit.find('\n') + 1;
  const std::size_t range_view_end = before_range_edit.find('\n',
                                                           range_view_start);
  if (!check(range_view_start != 0 && range_view_end != std::string::npos &&
                 range_view_end > range_view_start + 32,
             "locate the active long-line window for range editing"))
    return 1;

  session.set_selection(session.selection());
  DocumentSelection caret_before_range_edit;
  if (!check(session.document_selection(&caret_before_range_edit) &&
                 caret_before_range_edit.cursor > physical_line_start,
             "map the edited caret to its absolute document position"))
    return 1;
  const std::size_t inserted_byte = static_cast<std::size_t>(
      caret_before_range_edit.cursor - physical_line_start - 1);
  std::string expected_long_line = long_line;
  expected_long_line.insert(inserted_byte, "Z");

  std::size_t range_anchor = range_view_start + 32;
  while (range_anchor < range_view_end &&
         (static_cast<unsigned char>(before_range_edit[range_anchor]) &
          0xc0U) == 0x80U)
    ++range_anchor;
  if (!check(range_anchor < range_view_end,
             "choose a UTF-8 boundary inside the visible window"))
    return 1;
  session.set_selection({range_anchor, range_view_end});
  DocumentSelection range_before;
  if (!check(session.document_selection(&range_before),
             "map the visible part of a long-line selection"))
    return 1;
  if (!check(session.navigate_line_window(range_view_end, 1, true) ==
                 RequestStatus::queued,
             "extend the selection across a long-line window boundary"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      session.selection_extends_past_viewport();
             }),
             "load the offscreen portion of the selected range"))
    return 1;
  DocumentSelection offscreen_range;
  if (!check(session.document_selection(&offscreen_range) &&
                 offscreen_range.anchor == range_before.anchor &&
                 offscreen_range.cursor > range_before.cursor &&
                 session.progress().index_complete,
             "retain a complete indexed selection across the window edge"))
    return 1;

  const std::uint64_t range_begin =
      std::min(offscreen_range.anchor, offscreen_range.cursor);
  const std::uint64_t range_end =
      std::max(offscreen_range.anchor, offscreen_range.cursor);
  if (!check(range_begin >= physical_line_start &&
                 range_end <= physical_line_start + expected_long_line.size(),
             "keep the selected range within its physical long line"))
    return 1;
  expected_long_line.erase(
      static_cast<std::size_t>(range_begin - physical_line_start),
      static_cast<std::size_t>(range_end - range_begin));
  if (!check(session.replace_document_selection({}) == RequestStatus::queued,
             "delete a cross-window long-line selection"))
    return 1;

  bool range_edit_reported = false;
  bool range_edit_succeeded = false;
  const auto range_edit_deadline = std::chrono::steady_clock::now() + 15s;
  while (std::chrono::steady_clock::now() < range_edit_deadline) {
    SessionUpdate update;
    if (session.take_update(&update)) {
      if (update.source_failed) return 1;
      if (update.operation_finished &&
          update.operation == CompletionKind::edit) {
        range_edit_reported = true;
        range_edit_succeeded = update.operation_succeeded;
      }
    }
    if (range_edit_reported && range_edit_succeeded &&
        !session.operation_pending() && !session.viewport_pending())
      break;
    (void)session.wait_for_update(10ms);
  }
  const std::string range_edited_view = session.viewport_text();
  const std::size_t edited_row_start = range_edited_view.find('\n') + 1;
  const std::string edited_row = second_line(range_edited_view);
  DocumentSelection collapsed_selection;
  if (!check(range_edit_reported && range_edit_succeeded &&
                 !session.operation_pending() && !session.viewport_pending() &&
                 session.document_selection(&collapsed_selection) &&
                 collapsed_selection.anchor == range_begin &&
                 collapsed_selection.cursor == range_begin &&
                 session.line_window_active_at(edited_row_start) &&
                 expected_long_line
                     .substr(static_cast<std::size_t>(range_begin -
                                                      physical_line_start))
                     .starts_with(edited_row),
             "apply the range edit and keep its caret in the bounded window"))
    return 1;

  session.stop();
  return 0;
}
