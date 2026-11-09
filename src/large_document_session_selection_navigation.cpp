#include "large_document_session_prototype.hpp"

#include <algorithm>
#include <limits>

namespace plainroot::editor::prototype {

RequestStatus LargeDocumentSession::extend_selection_lines(
    std::int64_t delta) {
  if (delta == 0 || pending_view_id_ != 0 || pending_operation_id_ != 0 ||
      pending_save_id_ != 0 || pending_stream_id_ != 0 ||
      pending_find_id_ != 0 || pending_find_view_ ||
      deferred_edit_view_pending_ || lines_.empty() ||
      document_selection_is_all())
    return RequestStatus::invalid_argument;

  const SourceProgress current = source_.progress();
  if (current.indexed_line_starts == 0)
    return RequestStatus::invalid_argument;

  std::uint64_t cursor_offset = 0;
  if (!map_view_offset(selection_.cursor, &cursor_offset))
    return RequestStatus::invalid_argument;
  const std::uint64_t cursor_line_number =
      line_for_view_offset(selection_.cursor);
  const auto cursor_line = std::find_if(
      lines_.begin(), lines_.end(), [cursor_line_number](const ViewLine &line) {
        return line.line_number == cursor_line_number;
      });
  if (cursor_line == lines_.end() ||
      cursor_offset < cursor_line->document_byte_offset)
    return RequestStatus::invalid_argument;

  std::uint64_t target_line = cursor_line_number;
  if (delta < 0) {
    const auto amount = static_cast<std::uint64_t>(-(delta + 1)) + 1;
    target_line = amount >= target_line - 1 ? 1 : target_line - amount;
  } else {
    const auto amount = static_cast<std::uint64_t>(delta);
    if (amount > std::numeric_limits<std::uint64_t>::max() - target_line)
      return RequestStatus::invalid_argument;
    target_line += amount;
  }
  const std::uint64_t available_lines = current.line_count_exact
      ? current.known_line_starts
      : current.indexed_line_starts;
  target_line = std::min(target_line, available_lines);
  if (target_line == cursor_line_number) return RequestStatus::queued;

  const std::uint64_t cursor_column =
      cursor_offset - cursor_line->document_byte_offset;
  const std::size_t cursor_row = static_cast<std::size_t>(
      std::distance(lines_.begin(), cursor_line));
  const std::uint64_t requested_first =
      target_line > cursor_row ? target_line - cursor_row : 1;
  std::uint64_t next_first = requested_first;
  if (current.line_count_exact) {
    const std::uint64_t maximum_first =
        current.known_line_starts > kViewportLines
            ? current.known_line_starts - kViewportLines + 1
            : 1;
    next_first = std::min(next_first, maximum_first);
  }

  if (!document_selection_valid_) {
    document_selection_valid_ =
        map_view_offset(selection_.anchor, &document_selection_.anchor) &&
        map_view_offset(selection_.cursor, &document_selection_.cursor);
    if (!document_selection_valid_) return RequestStatus::invalid_argument;
    document_selection_anchor_line_ =
        line_for_view_offset(selection_.anchor);
    document_selection_cursor_line_ = cursor_line_number;
  }
  remember_document_selection_for_view_change();

  const std::uint64_t old_first = desired_first_line_;
  const std::uint64_t old_window_line = line_window_line_;
  const std::uint64_t old_window_offset = line_window_offset_;
  desired_first_line_ = next_first;
  line_window_line_ = 0;
  line_window_offset_ = 0;
  pending_selection_target_valid_ = true;
  pending_selection_target_line_ = target_line;
  pending_selection_target_column_ = cursor_column;
  pending_document_selection_valid_ = true;
  const RequestStatus result = request_view();
  if (result != RequestStatus::queued || pending_view_id_ == 0) {
    desired_first_line_ = old_first;
    line_window_line_ = old_window_line;
    line_window_offset_ = old_window_offset;
    pending_selection_target_valid_ = false;
    pending_document_selection_valid_ = false;
  }
  return result;
}

}  // namespace plainroot::editor::prototype
