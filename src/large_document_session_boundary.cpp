#include "large_document_session_prototype.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

namespace plainroot::editor::prototype {
namespace {

constexpr std::size_t kMaximumLineBytes =
    LargeDocumentSource::kMaximumLineBytes;
constexpr std::size_t kMaximumUtf8SequenceBytes = 4;

std::size_t displayed_line_bytes(const ViewLine &line) {
  return line.oversized ? std::string_view("\xe2\x80\xa6").size()
                        : line.utf8.size();
}

bool add_offset(std::uint64_t base, std::uint64_t delta,
                std::uint64_t *result) {
  if (result == nullptr ||
      delta > std::numeric_limits<std::uint64_t>::max() - base)
    return false;
  *result = base + delta;
  return true;
}

}  // namespace

RequestStatus LargeDocumentSession::navigate_line_window_boundary(
    std::size_t view_offset, bool to_end, bool extend_selection) {
  if (pending_view_id_ != 0 || pending_operation_id_ != 0 ||
      pending_stream_id_ != 0 || pending_save_id_ != 0 ||
      pending_find_id_ != 0 || pending_find_view_ ||
      deferred_edit_view_pending_ || lines_.empty() ||
      view_offset != selection_.cursor ||
      (extend_selection && !document_selection_valid_))
    return RequestStatus::invalid_argument;

  std::size_t line_view_start = 0;
  const ViewLine *selected_line = nullptr;
  for (const ViewLine &line : lines_) {
    const std::size_t line_view_end =
        line_view_start + displayed_line_bytes(line);
    if (view_offset >= line_view_start && view_offset <= line_view_end) {
      selected_line = &line;
      break;
    }
    line_view_start = line_view_end + 1;
  }
  if (selected_line == nullptr || !selected_line->windowed)
    return RequestStatus::invalid_argument;
  if (to_end && selected_line->byte_length == 0)
    return RequestStatus::index_pending;

  if (!to_end && selected_line->window_offset == 0)
    return RequestStatus::invalid_argument;
  if (to_end) {
    const std::uint64_t current_window_end =
        selected_line->window_offset + selected_line->utf8.size();
    if (current_window_end >= selected_line->byte_length)
      return RequestStatus::invalid_argument;
  }
  const std::uint64_t target_window_offset =
      to_end && selected_line->byte_length > kMaximumLineBytes
          ? selected_line->byte_length -
                (kMaximumLineBytes - kMaximumUtf8SequenceBytes)
          : 0;

  std::uint64_t target_document_offset = selected_line->document_byte_offset;
  if (to_end && !add_offset(target_document_offset, selected_line->byte_length,
                            &target_document_offset))
    return RequestStatus::invalid_argument;

  std::uint64_t current_document_cursor = 0;
  if (!map_view_offset(view_offset, &current_document_cursor) ||
      (extend_selection &&
       current_document_cursor != document_selection_.cursor))
    return RequestStatus::invalid_argument;

  const std::uint64_t previous_window_line = line_window_line_;
  const std::uint64_t previous_window_offset = line_window_offset_;
  const DocumentSelection previous_document_selection = document_selection_;
  const bool previous_document_selection_valid = document_selection_valid_;
  const std::uint32_t previous_document_anchor_affinity =
      document_selection_anchor_affinity_;
  const std::uint32_t previous_document_cursor_affinity =
      document_selection_cursor_affinity_;
  const bool previous_pending_document_selection_valid =
      pending_document_selection_valid_;
  const std::uint64_t previous_pending_document_anchor =
      pending_document_anchor_;
  const std::uint64_t previous_pending_document_cursor =
      pending_document_cursor_;
  const std::uint32_t previous_pending_document_anchor_affinity =
      pending_document_anchor_affinity_;
  const std::uint32_t previous_pending_document_cursor_affinity =
      pending_document_cursor_affinity_;
  const std::uint64_t previous_pending_anchor_line =
      pending_document_anchor_line_;
  const std::uint64_t previous_pending_cursor_line =
      pending_document_cursor_line_;
  const int previous_pending_window_selection_step =
      pending_window_selection_step_;
  const std::uint64_t previous_anchor_line = document_selection_anchor_line_;
  const std::uint64_t previous_cursor_line = document_selection_cursor_line_;

  line_window_line_ = selected_line->line_number;
  line_window_offset_ = target_window_offset;
  pending_document_anchor_ =
      extend_selection ? document_selection_.anchor : target_document_offset;
  pending_document_cursor_ = target_document_offset;
  const std::uint32_t target_affinity =
      to_end ? kCaretAffinityTrailing : kCaretAffinityLeading;
  pending_document_anchor_affinity_ = extend_selection
      ? document_selection_anchor_affinity_ : target_affinity;
  pending_document_cursor_affinity_ = target_affinity;
  pending_document_selection_valid_ = true;
  pending_window_selection_step_ = 0;
  document_selection_ = {pending_document_anchor_, pending_document_cursor_};
  document_selection_valid_ = true;
  document_selection_anchor_affinity_ = pending_document_anchor_affinity_;
  document_selection_cursor_affinity_ = pending_document_cursor_affinity_;
  document_selection_anchor_line_ =
      extend_selection ? previous_anchor_line : selected_line->line_number;
  document_selection_cursor_line_ = selected_line->line_number;
  pending_document_anchor_line_ = document_selection_anchor_line_;
  pending_document_cursor_line_ = document_selection_cursor_line_;

  std::uint64_t request_id = 0;
  const RequestStatus result = source_.request_line_window(
      desired_first_line_, kViewportLines, selected_line->line_number,
      target_window_offset, revision_, &request_id);
  if (result != RequestStatus::queued) {
    line_window_line_ = previous_window_line;
    line_window_offset_ = previous_window_offset;
    pending_document_selection_valid_ =
        previous_pending_document_selection_valid;
    pending_document_anchor_ = previous_pending_document_anchor;
    pending_document_cursor_ = previous_pending_document_cursor;
    pending_document_anchor_affinity_ =
        previous_pending_document_anchor_affinity;
    pending_document_cursor_affinity_ =
        previous_pending_document_cursor_affinity;
    pending_document_anchor_line_ = previous_pending_anchor_line;
    pending_document_cursor_line_ = previous_pending_cursor_line;
    pending_window_selection_step_ =
        previous_pending_window_selection_step;
    document_selection_ = previous_document_selection;
    document_selection_valid_ = previous_document_selection_valid;
    document_selection_anchor_affinity_ =
        previous_document_anchor_affinity;
    document_selection_cursor_affinity_ =
        previous_document_cursor_affinity;
    document_selection_anchor_line_ = previous_anchor_line;
    document_selection_cursor_line_ = previous_cursor_line;
    return result;
  }

  pending_view_id_ = request_id;
  pending_view_anchor_line_ = desired_first_line_;
  pending_view_append_ = false;
  return result;
}

}  // namespace plainroot::editor::prototype
