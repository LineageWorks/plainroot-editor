#include "large_document_session_prototype.hpp"

#include <algorithm>
#include <limits>

namespace plainroot::editor::prototype {
namespace {

bool is_utf8_continuation(char value) {
  return (static_cast<unsigned char>(value) & 0xc0U) == 0x80U;
}

}  // namespace

bool LargeDocumentSession::document_selection_is_all() const {
  if (!document_selection_valid_) return false;
  const SourceProgress current = source_.progress();
  return current.size_known &&
         std::min(document_selection_.anchor, document_selection_.cursor) == 0 &&
         std::max(document_selection_.anchor, document_selection_.cursor) ==
             current.source_size_bytes;
}

bool LargeDocumentSession::select_all() {
  if (pending_view_id_ != 0 || pending_operation_id_ != 0 ||
      pending_save_id_ != 0 || pending_stream_id_ != 0 ||
      pending_find_id_ != 0 || pending_find_view_ ||
      deferred_edit_view_pending_ || !viewport_ready())
    return false;

  const SourceProgress current = source_.progress();
  if (!current.index_complete || !current.line_count_exact ||
      !current.size_known)
    return false;

  document_selection_ = {0, current.source_size_bytes};
  document_selection_valid_ = true;
  document_selection_anchor_affinity_ = kCaretAffinityLeading;
  document_selection_cursor_affinity_ = kCaretAffinityTrailing;
  document_selection_anchor_line_ = 1;
  document_selection_cursor_line_ = current.known_line_starts;
  selection_ = {0, viewport_text_.size()};
  selection_anchor_affinity_ = kCaretAffinityLeading;
  selection_cursor_affinity_ = kCaretAffinityTrailing;
  return true;
}

RequestStatus LargeDocumentSession::replace_document_selection(
    std::string_view inserted) {
  if (pending_view_id_ != 0 || pending_operation_id_ != 0 ||
      pending_save_id_ != 0 || pending_stream_id_ != 0 ||
      pending_find_id_ != 0 || pending_find_view_ ||
      deferred_edit_view_pending_ || !document_selection_valid_ ||
      inserted.size() > LargeDocumentSource::kMaximumEditBytes)
    return RequestStatus::invalid_argument;

  const SourceProgress current = source_.progress();
  if (!current.index_complete || !current.line_count_exact ||
      !current.size_known)
    return RequestStatus::invalid_argument;

  const std::uint64_t begin = std::min(document_selection_.anchor,
                                       document_selection_.cursor);
  const std::uint64_t end = std::max(document_selection_.anchor,
                                     document_selection_.cursor);
  const bool whole_document = begin == 0 && end == current.source_size_bytes;
  if ((!whole_document && !selection_extends_past_viewport()) ||
      (!whole_document && begin == end) ||
      begin > current.source_size_bytes || end > current.source_size_bytes ||
      inserted.size() > std::numeric_limits<std::uint64_t>::max() - begin)
    return RequestStatus::invalid_argument;

  const ViewLine *selected_line = nullptr;
  bool window_range = false;
  std::uint64_t line_begin = 0;
  std::uint64_t window_offset = 0;
  if (!whole_document) {
    for (const ViewLine &line : lines_) {
      if (line.windowed && line.line_number == line_window_line_) {
        selected_line = &line;
        break;
      }
    }
    if (selected_line != nullptr &&
        selected_line->byte_length <=
            std::numeric_limits<std::uint64_t>::max() -
                selected_line->document_byte_offset) {
      line_begin = selected_line->document_byte_offset;
      const std::uint64_t line_end = line_begin + selected_line->byte_length;
      window_range = begin >= line_begin && end <= line_end;
      if (window_range) window_offset = begin - line_begin;
    }
  }

  std::uint64_t inserted_line_breaks = 0;
  std::size_t final_line_start = 0;
  for (std::size_t index = 0; index < inserted.size(); ++index) {
    if (inserted[index] != '\r' && inserted[index] != '\n') continue;
    if (inserted_line_breaks == std::numeric_limits<std::uint64_t>::max())
      return RequestStatus::invalid_argument;
    ++inserted_line_breaks;
    if (inserted[index] == '\r' && index + 1 < inserted.size() &&
        inserted[index + 1] == '\n')
      ++index;
    final_line_start = index + 1;
  }

  std::uint64_t base_line = 1;
  if (!whole_document) {
    base_line = document_selection_.anchor <= document_selection_.cursor
                    ? document_selection_anchor_line_
                    : document_selection_cursor_line_;
    if (base_line == 0) base_line = desired_first_line_;
  }
  if (inserted_line_breaks >
      std::numeric_limits<std::uint64_t>::max() - base_line)
    return RequestStatus::invalid_argument;
  const std::uint64_t next_cursor =
      begin + static_cast<std::uint64_t>(inserted.size());
  const std::uint64_t next_cursor_line = base_line + inserted_line_breaks;
  const std::uint64_t next_window_line = next_cursor_line;
  std::uint64_t next_window_offset = 0;
  if (whole_document) {
    const std::size_t final_line_bytes = inserted.size() - final_line_start;
    if (final_line_bytes > kMaximumEditableLineBytes) {
      next_window_offset = final_line_bytes - kMaximumEditableLineBytes;
      while (next_window_offset < final_line_bytes &&
             is_utf8_continuation(
                 inserted[final_line_start + next_window_offset]))
        ++next_window_offset;
    }
  } else if (window_range) {
    next_window_offset = inserted_line_breaks == 0
                             ? window_offset
                             : inserted.size() - final_line_start;
  }

  const std::uint64_t next_first_line = whole_document || window_range
      ? (next_window_line > kViewportLines
             ? next_window_line - kViewportLines + 1
             : 1)
      : (next_cursor_line > kViewportLines / 2
             ? next_cursor_line - kViewportLines / 2
             : 1);

  std::uint64_t request_id = 0;
  const RequestStatus result = source_.request_replace(
      begin, end - begin, inserted, revision_, &request_id, next_first_line,
      kViewportLines, whole_document && next_window_offset == 0
                          ? 0
                          : ((whole_document || window_range)
                                 ? next_window_line
                                 : 0),
      next_window_offset);
  if (result != RequestStatus::queued) return result;

  pending_operation_id_ = request_id;
  pending_document_anchor_ = next_cursor;
  pending_document_cursor_ = next_cursor;
  pending_document_anchor_affinity_ = kCaretAffinityLeading;
  pending_document_cursor_affinity_ = kCaretAffinityLeading;
  pending_document_anchor_line_ = next_cursor_line;
  pending_document_cursor_line_ = next_cursor_line;
  pending_document_selection_valid_ = true;
  pending_document_range_edit_ = true;
  line_window_line_ = (whole_document && next_window_offset == 0) ||
                              (!whole_document && !window_range)
                          ? 0
                          : next_window_line;
  line_window_offset_ = next_window_offset;
  desired_first_line_ = next_first_line;
  if (whole_document) viewport_first_line_ = 0;
  pending_edit_view_text_.clear();
  pending_edit_view_match_ = false;
  return result;
}

RequestStatus LargeDocumentSession::stream_document_selection(
    int output_fd, std::uint64_t *byte_length) {
  if (byte_length != nullptr) *byte_length = 0;
  if (byte_length == nullptr || output_fd < 0 || pending_view_id_ != 0 ||
      pending_operation_id_ != 0 || pending_save_id_ != 0 ||
      pending_stream_id_ != 0 || pending_find_id_ != 0 || pending_find_view_ ||
      deferred_edit_view_pending_ || !document_selection_valid_)
    return RequestStatus::invalid_argument;

  const std::uint64_t begin = std::min(document_selection_.anchor,
                                       document_selection_.cursor);
  const std::uint64_t end = std::max(document_selection_.anchor,
                                     document_selection_.cursor);
  const SourceProgress current = source_.progress();
  if (!current.size_known || begin == end || end > current.source_size_bytes)
    return RequestStatus::invalid_argument;

  std::uint64_t request_id = 0;
  const auto result = source_.request_stream_range(
      begin, end - begin, revision_, output_fd, &request_id);
  if (result != RequestStatus::queued) return result;
  pending_stream_id_ = request_id;
  pending_stream_length_ = end - begin;
  *byte_length = pending_stream_length_;
  return result;
}

bool LargeDocumentSession::cancel_stream() {
  return pending_stream_id_ != 0 &&
         source_.cancel_stream(pending_stream_id_);
}

}  // namespace plainroot::editor::prototype
