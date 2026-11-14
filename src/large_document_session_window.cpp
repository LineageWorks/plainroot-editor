#include "large_document_session_prototype.hpp"
#include "large_document_profile.hpp"
#include "large_document_grapheme.hpp"

#include <algorithm>
#include <limits>

namespace plainroot::editor::prototype {
namespace {

constexpr std::string_view kElision = "\xe2\x80\xa6";
constexpr std::size_t kBackwardWindowStep =
    LargeDocumentSource::kMaximumLineBytes - 4;

std::size_t view_line_bytes(const ViewLine &line) {
  return line.oversized ? kElision.size() : line.utf8.size();
}

bool add_u64(std::uint64_t left, std::uint64_t right,
             std::uint64_t *result) {
  if (result == nullptr ||
      right > std::numeric_limits<std::uint64_t>::max() - left)
    return false;
  *result = left + right;
  return true;
}

bool window_edge_run_level(const ViewLine &line, bool logical_start,
                           std::uint64_t byte_boundary,
                           std::uint32_t *level) {
  if (level == nullptr || !line.source_bidi_window_resolved)
    return false;
  for (const auto &run : line.source_bidi_visual_runs) {
    if ((logical_start && run.byte_start == byte_boundary) ||
        (!logical_start && run.byte_end == byte_boundary)) {
      *level = run.resolved_level;
      return true;
    }
  }
  return false;
}

const SourceBidiNavigationRun *navigation_run_at(
    const ViewLine &line, std::uint64_t byte_offset,
    std::uint32_t affinity) {
  if (!line.source_bidi_global_navigation_resolved)
    return nullptr;
  for (const auto &run : line.source_bidi_navigation_runs) {
    const bool contains = affinity == kCaretAffinityTrailing
        ? byte_offset > run.window_byte_start &&
              byte_offset <= run.window_byte_end
        : byte_offset >= run.window_byte_start &&
              byte_offset < run.window_byte_end;
    if (contains) return &run;
  }
  // At a clipped paragraph edge there may be no local run on the affinity's
  // preferred side. Use the run that actually reaches the visible boundary.
  for (const auto &run : line.source_bidi_navigation_runs) {
    if (byte_offset >= run.window_byte_start &&
        byte_offset <= run.window_byte_end)
      return &run;
  }
  return nullptr;
}

bool run_intersects_window(
    const plainroot_render_text_bidi_source_global_visual_run_v1 &run,
    std::uint64_t window_start, std::uint64_t window_end) {
  return run.byte_start < window_end && run.byte_end > window_start;
}

}  // namespace

bool LargeDocumentSession::line_window_active_at(
    std::size_t view_offset) const {
  const std::uint64_t line_number = line_for_view_offset(view_offset);
  return std::any_of(lines_.begin(), lines_.end(),
                     [line_number](const ViewLine &line) {
                       return line.line_number == line_number && line.windowed;
                     });
}

bool LargeDocumentSession::line_window_seek_info(
    LineWindowSeekInfo *info) const {
  if (info == nullptr || lines_.empty()) return false;
  *info = {};
  const SourceProgress source_progress = source_.progress();
  if (!source_progress.index_complete || !source_progress.line_count_exact)
    return false;

  const std::uint64_t selected_line = line_for_view_offset(selection_.cursor);
  const ViewLine *seek_line = nullptr;
  for (const ViewLine &line : lines_) {
    if (line.line_number == selected_line &&
        (line.windowed || line.oversized) &&
        line.byte_length > kMaximumEditableLineBytes) {
      seek_line = &line;
      break;
    }
  }
  // Keep the position control available while the caret is on another row in
  // the same viewport. There can be at most one actively windowed long line.
  if (seek_line == nullptr) {
    for (const ViewLine &line : lines_) {
      if (line.windowed &&
          line.byte_length > kMaximumEditableLineBytes) {
        seek_line = &line;
        break;
      }
    }
  }
  if (seek_line == nullptr) return false;

  info->line_number = seek_line->line_number;
  info->byte_length = seek_line->byte_length;
  info->cursor_offset = seek_line->window_offset;
  info->window_offset = seek_line->windowed ? seek_line->window_offset : 0;
  info->window_length = seek_line->windowed ? seek_line->utf8.size() : 0;
  // A remote seek updates the document selection as soon as its bounded
  // window request is queued, while the local viewport selection remains at
  // the previous window until the read completes. Prefer the document
  // position for that long line so controls such as the position slider keep
  // showing the requested target during the asynchronous read.
  if (document_selection_valid_ &&
      document_selection_cursor_line_ == seek_line->line_number &&
      document_selection_.cursor >= seek_line->document_byte_offset) {
    info->cursor_offset = std::min(
        document_selection_.cursor - seek_line->document_byte_offset,
        seek_line->byte_length - 1);
  } else if (line_for_view_offset(selection_.cursor) ==
             seek_line->line_number) {
    std::uint64_t document_cursor = 0;
    if (map_view_offset(selection_.cursor, &document_cursor) &&
        document_cursor >= seek_line->document_byte_offset) {
      info->cursor_offset = std::min(
          document_cursor - seek_line->document_byte_offset,
          seek_line->byte_length - 1);
    }
  }
  return true;
}

RequestStatus LargeDocumentSession::seek_line_window(
    std::uint64_t line_number, std::uint64_t byte_offset) {
  if (line_number == 0 || lines_.empty() || pending_view_id_ != 0 ||
      pending_operation_id_ != 0 || pending_stream_id_ != 0 ||
      pending_save_id_ != 0 || pending_find_id_ != 0 || pending_find_view_ ||
      deferred_edit_view_pending_)
    return RequestStatus::invalid_argument;

  const SourceProgress source_progress = source_.progress();
  if (!source_progress.index_complete || !source_progress.line_count_exact)
    return RequestStatus::index_pending;

  std::size_t line_view_start = 0;
  const ViewLine *selected_line = nullptr;
  for (const ViewLine &line : lines_) {
    if (line.line_number == line_number) {
      selected_line = &line;
      break;
    }
    line_view_start += view_line_bytes(line) + 1;
  }
  if (selected_line == nullptr ||
      (!selected_line->windowed && !selected_line->oversized) ||
      selected_line->byte_length <= kMaximumEditableLineBytes ||
      byte_offset >= selected_line->byte_length)
    return RequestStatus::invalid_argument;

  std::uint64_t selected_document_offset = 0;
  if (!add_u64(selected_line->document_byte_offset, byte_offset,
               &selected_document_offset))
    return RequestStatus::invalid_argument;

  if (selected_line->windowed &&
      byte_offset >= selected_line->window_offset &&
      byte_offset - selected_line->window_offset <= selected_line->utf8.size()) {
    std::size_t line_offset = static_cast<std::size_t>(
        byte_offset - selected_line->window_offset);
    if (!detail::nearest_grapheme_boundary(selected_line->utf8, line_offset,
                                           &line_offset))
      return RequestStatus::invalid_argument;
    const std::size_t view_offset = line_view_start + line_offset;
    set_selection({view_offset, view_offset}, kCaretAffinityLeading,
                  kCaretAffinityLeading);
    return RequestStatus::queued;
  }

  return request_line_window(*selected_line, byte_offset,
                             selected_document_offset, false, 0,
                             selection_.cursor, false, true);
}

RequestStatus LargeDocumentSession::navigate_line_window_horizontal(
    std::size_t view_offset, bool right, bool fallback_rtl,
    bool extend_selection) {
  std::size_t line_view_start = 0;
  for (const ViewLine &line : lines_) {
    const std::size_t line_view_end = line_view_start + view_line_bytes(line);
    if (view_offset < line_view_start || view_offset > line_view_end) {
      line_view_start = line_view_end + 1;
      continue;
    }
    if (line.windowed && line.source_bidi_global_navigation_resolved &&
        view_offset - line_view_start <= line.utf8.size() &&
        line.window_offset <=
            std::numeric_limits<std::uint64_t>::max() - line.utf8.size()) {
      const std::uint64_t window_end =
          line.window_offset + line.utf8.size();
      const std::uint64_t caret_offset = line.window_offset +
          static_cast<std::uint64_t>(view_offset - line_view_start);
      const auto *navigation = navigation_run_at(
          line, caret_offset, selection_cursor_affinity_);
      if (navigation != nullptr) {
        const bool run_rtl =
            navigation->current.direction == PLAINROOT_RENDER_TEXT_RTL;
        const std::uint64_t current_run_start =
            navigation->current.byte_start;
        const std::uint64_t current_run_end =
            navigation->current.byte_end;
        const bool continues_outside_window = right
            ? (run_rtl
                   ? caret_offset == line.window_offset &&
                         current_run_start < line.window_offset
                   : caret_offset == window_end &&
                         current_run_end > window_end)
            : (run_rtl
                   ? caret_offset == window_end &&
                         current_run_end > window_end
                   : caret_offset == line.window_offset &&
                         current_run_start < line.window_offset);
        const int logical_step = right != run_rtl ? 1 : -1;
        if (continues_outside_window) {
          std::uint64_t document_offset = line.document_byte_offset;
          const std::uint64_t edge_offset =
              right ? (run_rtl ? line.window_offset : window_end)
                    : (run_rtl ? window_end : line.window_offset);
          if (!add_u64(document_offset, edge_offset, &document_offset))
            return RequestStatus::invalid_argument;
          const std::uint64_t request_offset =
              edge_offset == line.window_offset &&
                      current_run_start < line.window_offset
                  ? (line.window_offset > kBackwardWindowStep
                         ? line.window_offset - kBackwardWindowStep
                         : 0)
                  : edge_offset;
          return request_line_window(line, request_offset, document_offset,
                                     extend_selection, logical_step,
                                     view_offset, false);
        }

        const bool at_visual_run_edge = right
            ? (run_rtl ? caret_offset == current_run_start
                       : caret_offset == current_run_end)
            : (run_rtl ? caret_offset == current_run_end
                       : caret_offset == current_run_start);
        const bool has_neighbor = right ? navigation->has_next
                                        : navigation->has_previous;
        if (at_visual_run_edge && has_neighbor) {
          const auto &neighbor = right ? navigation->next
                                       : navigation->previous;
          if (!run_intersects_window(neighbor, line.window_offset,
                                     window_end)) {
            const bool neighbor_rtl =
                neighbor.direction == PLAINROOT_RENDER_TEXT_RTL;
            const std::uint64_t target_offset = right
                ? (neighbor_rtl ? neighbor.byte_end : neighbor.byte_start)
                : (neighbor_rtl ? neighbor.byte_start : neighbor.byte_end);
            const std::uint32_t target_affinity = right
                ? (neighbor_rtl ? kCaretAffinityTrailing
                                : kCaretAffinityLeading)
                : (neighbor_rtl ? kCaretAffinityLeading
                                : kCaretAffinityTrailing);
            std::uint64_t target_document_offset = line.document_byte_offset;
            if (!add_u64(target_document_offset, target_offset,
                         &target_document_offset))
              return RequestStatus::invalid_argument;
            const std::uint64_t request_offset =
                target_offset == line.byte_length && target_offset != 0
                    ? target_offset - 1
                    : target_offset;
            return request_line_window(
                line, request_offset, target_document_offset,
                extend_selection, 0, view_offset, false, false,
                target_affinity);
          }
        }
      }
    }
    break;
  }
  const bool rtl = line_window_boundary_is_rtl_at(view_offset, fallback_rtl);
  return navigate_line_window(view_offset, right != rtl ? 1 : -1,
                              extend_selection);
}

bool LargeDocumentSession::line_window_boundary_is_rtl_at(
    std::size_t view_offset, bool fallback_rtl) const {
  const bool paragraph_rtl = paragraph_is_rtl_at(view_offset, fallback_rtl);
  std::size_t line_view_start = 0;
  for (const ViewLine &line : lines_) {
    const std::size_t line_view_end = line_view_start + view_line_bytes(line);
    if (view_offset < line_view_start || view_offset > line_view_end) {
      line_view_start = line_view_end + 1;
      continue;
    }
    if (!line.windowed || !line.source_bidi_window_resolved)
      return paragraph_rtl;

    if (line.source_bidi_global_navigation_resolved &&
        view_offset - line_view_start <= line.utf8.size() &&
        line.window_offset <=
            std::numeric_limits<std::uint64_t>::max() - line.utf8.size()) {
      const auto *navigation = navigation_run_at(
          line,
          line.window_offset +
              static_cast<std::uint64_t>(view_offset - line_view_start),
          selection_cursor_affinity_);
      if (navigation != nullptr)
        return navigation->current.direction == PLAINROOT_RENDER_TEXT_RTL;
    }

    std::uint64_t window_end = 0;
    if (!add_u64(line.window_offset, line.utf8.size(), &window_end))
      return paragraph_rtl;

    std::uint32_t edge_level = 0;
    if (view_offset == line_view_start && line.window_offset != 0 &&
        line.source_bidi_has_preceding_level &&
        window_edge_run_level(line, true, line.window_offset, &edge_level)) {
      if (((edge_level ^ line.source_bidi_preceding_resolved_level) & 1U) == 0)
        return (edge_level & 1U) != 0;
      return paragraph_rtl;
    }
    if (view_offset == line_view_end && window_end < line.byte_length &&
        line.source_bidi_has_following_level &&
        window_edge_run_level(line, false, window_end, &edge_level)) {
      if (((edge_level ^ line.source_bidi_following_resolved_level) & 1U) == 0)
        return (edge_level & 1U) != 0;
      return paragraph_rtl;
    }
    return paragraph_rtl;
  }
  return paragraph_rtl;
}

RequestStatus LargeDocumentSession::navigate_line_window(
    std::size_t view_offset, int direction, bool extend_selection) {
  const bool waiting_for_append =
      pending_view_id_ != 0 && pending_view_append_ &&
      pending_view_anchor_line_ == desired_first_line_ &&
      viewport_first_line_ == desired_first_line_;
  if ((direction != -1 && direction != 0 && direction != 1) ||
      (pending_view_id_ != 0 && !waiting_for_append) ||
      pending_operation_id_ != 0 || pending_stream_id_ != 0 ||
      pending_save_id_ != 0 || pending_find_id_ != 0 || pending_find_view_ ||
      deferred_edit_view_pending_ || lines_.empty() ||
      (extend_selection && direction == 0) ||
      (!extend_selection && selection_.anchor != selection_.cursor) ||
      (extend_selection && !document_selection_valid_) ||
      view_offset != selection_.cursor)
    return RequestStatus::invalid_argument;

  std::size_t line_view_start = 0;
  const ViewLine *selected_line = nullptr;
  for (const ViewLine &line : lines_) {
    const std::size_t line_view_end = line_view_start + view_line_bytes(line);
    if (view_offset >= line_view_start && view_offset <= line_view_end) {
      selected_line = &line;
      break;
    }
    line_view_start = line_view_end + 1;
  }
  if (selected_line == nullptr)
    return RequestStatus::invalid_argument;

  std::uint64_t requested_offset = 0;
  std::uint64_t selected_document_offset = selected_line->document_byte_offset;
  if (selected_line->oversized) {
    requested_offset = 0;
  } else if (selected_line->windowed && direction > 0) {
    const std::size_t line_view_end =
        line_view_start + view_line_bytes(*selected_line);
    if (view_offset != line_view_end ||
        selected_line->window_offset >
            std::numeric_limits<std::uint64_t>::max() -
                selected_line->utf8.size())
      return RequestStatus::invalid_argument;
    requested_offset = selected_line->window_offset +
                       selected_line->utf8.size();
    if (selected_line->byte_length != 0 &&
        requested_offset >= selected_line->byte_length)
      return RequestStatus::invalid_argument;
    if (!add_u64(selected_line->document_byte_offset, requested_offset,
                 &selected_document_offset))
      return RequestStatus::invalid_argument;
  } else if (selected_line->windowed && direction < 0) {
    if (view_offset != line_view_start || selected_line->window_offset == 0)
      return RequestStatus::invalid_argument;
    requested_offset = selected_line->window_offset > kBackwardWindowStep
                           ? selected_line->window_offset -
                                 kBackwardWindowStep
                           : 0;
    if (!add_u64(selected_line->document_byte_offset,
                 selected_line->window_offset, &selected_document_offset))
      return RequestStatus::invalid_argument;
  } else {
    return RequestStatus::invalid_argument;
  }

  return request_line_window(*selected_line, requested_offset,
                             selected_document_offset, extend_selection,
                             direction, view_offset, waiting_for_append,
                             false);
}

RequestStatus LargeDocumentSession::request_line_window(
    const ViewLine &selected_line, std::uint64_t requested_offset,
    std::uint64_t selected_document_offset, bool extend_selection,
    int direction, std::size_t view_offset, bool waiting_for_append,
    bool line_window_seek,
    std::optional<std::uint32_t> target_cursor_affinity) {
  if (large_document_profile_enabled())
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=line-window-request "
                 "line=%llu view_offset=%zu current_offset=%llu "
                 "requested_offset=%llu "
                 "direction=%d pending=%llu append=%u\n",
                 static_cast<unsigned long long>(selected_line.line_number),
                 view_offset,
                 static_cast<unsigned long long>(selected_line.window_offset),
                 static_cast<unsigned long long>(requested_offset), direction,
                 static_cast<unsigned long long>(pending_view_id_),
                 waiting_for_append ? 1U : 0U);

  std::uint64_t previous_document_cursor = selected_document_offset;
  if (extend_selection &&
      (!map_view_offset(view_offset, &previous_document_cursor) ||
       previous_document_cursor != document_selection_.cursor))
    return RequestStatus::invalid_argument;

  const std::uint64_t previous_window_line = line_window_line_;
  const std::uint64_t previous_window_offset = line_window_offset_;
  const DocumentSelection previous_selection = document_selection_;
  const bool previous_document_selection_valid = document_selection_valid_;
  const std::uint32_t previous_document_anchor_affinity =
      document_selection_anchor_affinity_;
  const std::uint32_t previous_document_cursor_affinity =
      document_selection_cursor_affinity_;
  const std::uint64_t previous_anchor_line =
      document_selection_anchor_line_;
  const std::uint64_t previous_cursor_line =
      document_selection_cursor_line_;
  line_window_line_ = selected_line.line_number;
  line_window_offset_ = requested_offset;
  pending_document_anchor_ = extend_selection
      ? document_selection_.anchor : selected_document_offset;
  pending_document_cursor_ = selected_document_offset;
  pending_document_anchor_affinity_ = extend_selection
      ? document_selection_anchor_affinity_
      : target_cursor_affinity.value_or(
            line_window_seek ? kCaretAffinityLeading
                             : selection_cursor_affinity_);
  pending_document_cursor_affinity_ = target_cursor_affinity.value_or(
      line_window_seek ? kCaretAffinityLeading : selection_cursor_affinity_);
  pending_document_selection_valid_ = true;
  pending_window_selection_step_ = extend_selection ? direction : 0;
  document_selection_ = {pending_document_anchor_, pending_document_cursor_};
  document_selection_valid_ = true;
  document_selection_anchor_affinity_ = pending_document_anchor_affinity_;
  document_selection_cursor_affinity_ = pending_document_cursor_affinity_;
  document_selection_anchor_line_ = extend_selection
      ? previous_anchor_line
      : selected_line.line_number;
  document_selection_cursor_line_ = selected_line.line_number;
  pending_document_anchor_line_ = document_selection_anchor_line_;
  pending_document_cursor_line_ = document_selection_cursor_line_;

  if (waiting_for_append) {
    pending_line_window_seek_ = line_window_seek;
    return RequestStatus::queued;
  }

  std::uint64_t request_id = 0;
  const RequestStatus result = source_.request_line_window(
      desired_first_line_, kViewportLines, line_window_line_,
      line_window_offset_, revision_, &request_id);
  if (result != RequestStatus::queued) {
    line_window_line_ = previous_window_line;
    line_window_offset_ = previous_window_offset;
    pending_document_selection_valid_ = false;
    pending_window_selection_step_ = 0;
    document_selection_ = previous_selection;
    document_selection_valid_ = previous_document_selection_valid;
    document_selection_anchor_affinity_ =
        previous_document_anchor_affinity;
    document_selection_cursor_affinity_ =
        previous_document_cursor_affinity;
    document_selection_anchor_line_ = previous_anchor_line;
    document_selection_cursor_line_ = previous_cursor_line;
    pending_line_window_seek_ = false;
    return result;
  }
  pending_view_id_ = request_id;
  pending_line_window_seek_ = line_window_seek;
  pending_view_anchor_line_ = desired_first_line_;
  pending_view_append_ = false;
  return RequestStatus::queued;
}

RequestStatus LargeDocumentSession::navigate_line_window_edge(
    int direction, bool extend_selection) {
  if (direction != -1 && direction != 1)
    return RequestStatus::invalid_argument;

  const std::uint64_t cursor_line = line_for_view_offset(selection_.cursor);
  std::size_t line_view_start = 0;
  for (const ViewLine &line : lines_) {
    const std::size_t line_view_end = line_view_start + view_line_bytes(line);
    if (line.line_number == cursor_line &&
        selection_.cursor >= line_view_start &&
        selection_.cursor <= line_view_end) {
      if (!line.windowed)
        return RequestStatus::invalid_argument;
      const std::size_t edge = direction > 0 ? line_view_end : line_view_start;
      Selection next = selection_;
      next.cursor = edge;
      if (!extend_selection)
        next.anchor = edge;
      const std::uint32_t edge_affinity = direction > 0
          ? kCaretAffinityTrailing : kCaretAffinityLeading;
      set_selection(next,
                    extend_selection ? selection_anchor_affinity_
                                     : edge_affinity,
                    edge_affinity);
      return navigate_line_window(edge, direction, extend_selection);
    }
    line_view_start = line_view_end + 1;
  }
  return RequestStatus::invalid_argument;
}

}  // namespace plainroot::editor::prototype
