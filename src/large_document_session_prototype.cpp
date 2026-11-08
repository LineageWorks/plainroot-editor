#include "large_document_session_prototype.hpp"

#include <algorithm>
#include <limits>

namespace plainroot::editor::prototype {

LargeDocumentSession::LargeDocumentSession(std::string path, Wakeup wakeup,
                                           void *wakeup_data)
    : source_path_(path), source_(std::move(path), wakeup, wakeup_data) {}

bool LargeDocumentSession::start() {
  if (!source_.start()) return false;
  return request_view() == RequestStatus::queued;
}

void LargeDocumentSession::stop() { source_.stop(); }

bool LargeDocumentSession::wait_for_update(
    std::chrono::milliseconds timeout) {
  return source_.wait_for_completion(timeout);
}

RequestStatus LargeDocumentSession::request_view() {
  if (pending_view_id_ != 0 || pending_operation_id_ != 0)
    return RequestStatus::queued;
  const bool append = viewport_first_line_ == desired_first_line_ &&
                      !lines_.empty() &&
                      lines_.size() < kViewportLines;
  const std::uint64_t first_line =
      append ? lines_.back().line_number + 1 : desired_first_line_;
  const std::uint32_t line_count =
      append ? kViewportLines - static_cast<std::uint32_t>(lines_.size())
             : kViewportLines;
  std::uint64_t request_id = 0;
  const auto result = source_.request_lines(
      first_line, line_count, revision_, &request_id);
  if (result == RequestStatus::queued) {
    pending_view_id_ = request_id;
    pending_view_anchor_line_ = desired_first_line_;
    pending_view_append_ = append;
  }
  return result;
}

RequestStatus LargeDocumentSession::navigate_lines(std::int64_t delta) {
  const SourceProgress current = source_.progress();
  std::uint64_t next = desired_first_line_;
  if (delta < 0) {
    const auto amount = static_cast<std::uint64_t>(-(delta + 1)) + 1;
    next = amount >= next - 1 ? 1 : next - amount;
  } else if (delta > 0) {
    const auto amount = static_cast<std::uint64_t>(delta);
    if (amount > std::numeric_limits<std::uint64_t>::max() - next)
      return RequestStatus::invalid_argument;
    next += amount;
  }
  if (current.line_count_exact) {
    const std::uint64_t maximum_first =
        current.known_line_starts > kViewportLines
            ? current.known_line_starts - kViewportLines + 1
            : 1;
    next = std::min(next, maximum_first);
  }
  if (next == desired_first_line_ && pending_view_id_ == 0)
    return RequestStatus::queued;
  desired_first_line_ = next;
  return request_view();
}

RequestStatus LargeDocumentSession::navigate_to_line(
    std::uint64_t one_based_line) {
  if (one_based_line == 0) return RequestStatus::invalid_argument;
  const SourceProgress current = source_.progress();
  if (current.line_count_exact && one_based_line > current.known_line_starts)
    return RequestStatus::invalid_argument;
  desired_first_line_ = one_based_line;
  if (current.line_count_exact) {
    const std::uint64_t maximum_first =
        current.known_line_starts > kViewportLines
            ? current.known_line_starts - kViewportLines + 1
            : 1;
    desired_first_line_ = std::min(desired_first_line_, maximum_first);
  }
  return request_view();
}

bool LargeDocumentSession::compute_edit(std::string_view before,
                                        std::string_view after,
                                        std::size_t *prefix,
                                        std::size_t *removed_end,
                                        std::size_t *inserted_end) {
  if (prefix == nullptr || removed_end == nullptr || inserted_end == nullptr)
    return false;
  std::size_t common = 0;
  const std::size_t limit = std::min(before.size(), after.size());
  while (common < limit && before[common] == after[common]) ++common;
  while (common > 0 &&
         ((common < before.size() &&
           (static_cast<unsigned char>(before[common]) & 0xc0U) == 0x80U) ||
          (common < after.size() &&
           (static_cast<unsigned char>(after[common]) & 0xc0U) == 0x80U)))
    --common;

  std::size_t suffix = 0;
  while (suffix < before.size() - common &&
         suffix < after.size() - common &&
         before[before.size() - suffix - 1] ==
             after[after.size() - suffix - 1])
    ++suffix;
  while (suffix > 0) {
    const std::size_t before_start = before.size() - suffix;
    const std::size_t after_start = after.size() - suffix;
    const bool splits_codepoint =
        (before_start < before.size() &&
         (static_cast<unsigned char>(before[before_start]) & 0xc0U) == 0x80U) ||
        (after_start < after.size() &&
         (static_cast<unsigned char>(after[after_start]) & 0xc0U) == 0x80U);
    if (!splits_codepoint) break;
    --suffix;
  }
  *prefix = common;
  *removed_end = before.size() - suffix;
  *inserted_end = after.size() - suffix;
  return common <= *removed_end && common <= *inserted_end;
}

bool LargeDocumentSession::map_view_offset(
    std::size_t view_offset, std::uint64_t *document_offset) const {
  if (document_offset == nullptr || lines_.empty()) return false;

  std::size_t local_start = 0;
  view_offset = std::min(view_offset, viewport_text_.size());
  for (std::size_t index = 0; index < lines_.size(); ++index) {
    const auto &line = lines_[index];
    const std::size_t display_size = line.oversized ? 3 : line.utf8.size();
    const std::size_t local_end = local_start + display_size;
    if (line.oversized && view_offset > local_start &&
        view_offset < local_end)
      return false;
    if (view_offset == local_start) {
      *document_offset = line.document_byte_offset;
      return true;
    }
    if (view_offset == local_end) {
      if (line.oversized && line.byte_length == 0) return false;
      const auto length = line.oversized ? line.byte_length : line.utf8.size();
      if (length > std::numeric_limits<std::uint64_t>::max() -
                       line.document_byte_offset)
        return false;
      *document_offset = line.document_byte_offset + length;
      return true;
    }
    if (!line.oversized && view_offset < local_end) {
      const auto delta = static_cast<std::uint64_t>(view_offset - local_start);
      if (delta > std::numeric_limits<std::uint64_t>::max() -
                      line.document_byte_offset)
        return false;
      *document_offset = line.document_byte_offset + delta;
      return true;
    }
    if (index + 1 < lines_.size()) {
      const std::size_t next_line_start = local_end + 1;
      if (view_offset == next_line_start) {
        *document_offset = lines_[index + 1].document_byte_offset;
        return true;
      }
      local_start = next_line_start;
    }
  }

  const auto &last = lines_.back();
  *document_offset = last.document_byte_offset + last.utf8.size();
  return true;
}

bool LargeDocumentSession::edit_touches_oversized_placeholder(
    std::size_t begin, std::size_t end) const {
  std::size_t local_start = 0;
  for (std::size_t index = 0; index < lines_.size(); ++index) {
    const auto &line = lines_[index];
    const std::size_t display_size = line.oversized ? 3 : line.utf8.size();
    const std::size_t local_end = local_start + display_size;
    if (line.oversized) {
      if (begin == end) {
        if (begin >= local_start && begin <= local_end) return true;
      } else if (begin < local_end && end > local_start) {
        return true;
      }
    }
    if (index + 1 < lines_.size()) local_start = local_end + 1;
  }
  return false;
}

RequestStatus LargeDocumentSession::replace_view(
    std::string_view next_text, Selection next_selection) {
  if (pending_operation_id_ != 0 || pending_save_id_ != 0 ||
      lines_.empty() || next_text.size() > LargeDocumentSource::kMaximumEditBytes)
    return RequestStatus::invalid_argument;
  std::size_t prefix = 0;
  std::size_t removed_end = 0;
  std::size_t inserted_end = 0;
  if (!compute_edit(viewport_text_, next_text, &prefix, &removed_end,
                    &inserted_end))
    return RequestStatus::invalid_argument;
  if (prefix == removed_end && prefix == inserted_end)
    return RequestStatus::queued;
  if (edit_touches_oversized_placeholder(prefix, removed_end))
    return RequestStatus::invalid_argument;

  std::uint64_t document_begin = 0;
  std::uint64_t document_end = 0;
  if (!map_view_offset(prefix, &document_begin) ||
      !map_view_offset(removed_end, &document_end) ||
      document_end < document_begin)
    return RequestStatus::invalid_argument;

  std::uint64_t request_id = 0;
  const auto result = source_.request_replace(
      document_begin, document_end - document_begin,
      next_text.substr(prefix, inserted_end - prefix), revision_, &request_id);
  if (result == RequestStatus::queued) {
    pending_operation_id_ = request_id;
    pending_selection_ = next_selection;
  }
  return result;
}

RequestStatus LargeDocumentSession::undo() {
  if (pending_operation_id_ != 0 || pending_save_id_ != 0)
    return RequestStatus::queue_full;
  std::uint64_t request_id = 0;
  const auto result = source_.request_undo(revision_, &request_id);
  if (result == RequestStatus::queued) pending_operation_id_ = request_id;
  return result;
}

RequestStatus LargeDocumentSession::redo() {
  if (pending_operation_id_ != 0 || pending_save_id_ != 0)
    return RequestStatus::queue_full;
  std::uint64_t request_id = 0;
  const auto result = source_.request_redo(revision_, &request_id);
  if (result == RequestStatus::queued) pending_operation_id_ = request_id;
  return result;
}

RequestStatus LargeDocumentSession::save_as(std::string_view path,
                                            bool allow_overwrite) {
  if (pending_operation_id_ != 0 || pending_save_id_ != 0)
    return RequestStatus::queue_full;
  std::uint64_t request_id = 0;
  const auto result = source_.request_save_as(path, revision_, allow_overwrite,
                                               &request_id);
  if (result == RequestStatus::queued) pending_save_id_ = request_id;
  return result;
}

bool LargeDocumentSession::update_viewport(const ViewCompletion &completion,
                                           bool append) {
  if (completion.error != SourceError::none || completion.lines.empty())
    return false;
  try {
    std::vector<ViewLine> next_lines;
    if (append) next_lines = lines_;
    next_lines.insert(next_lines.end(), completion.lines.begin(),
                      completion.lines.end());
    std::size_t display_bytes = 0;
    for (std::size_t index = 0; index < next_lines.size(); ++index) {
      auto &line = next_lines[index];
      const std::size_t separator_bytes = index == 0 ? 0 : 1;
      const std::size_t remaining_rows = next_lines.size() - index - 1;
      const std::size_t future_placeholder_bytes = remaining_rows * 4;
      const std::size_t text_bytes = line.oversized ? 3 : line.utf8.size();
      const bool text_fits =
          display_bytes <= kMaximumViewportTextBytes &&
          separator_bytes <= kMaximumViewportTextBytes - display_bytes &&
          text_bytes <= kMaximumViewportTextBytes - display_bytes -
                            separator_bytes &&
          future_placeholder_bytes <=
              kMaximumViewportTextBytes - display_bytes - separator_bytes -
                  text_bytes;
      if (!text_fits && !line.oversized) {
        line.oversized = true;
        line.utf8.clear();
      }
      const std::size_t retained_bytes = line.oversized ? 3 : line.utf8.size();
      if (display_bytes > kMaximumViewportTextBytes ||
          separator_bytes > kMaximumViewportTextBytes - display_bytes ||
          retained_bytes > kMaximumViewportTextBytes - display_bytes -
                               separator_bytes) {
        return false;
      }
      display_bytes += separator_bytes + retained_bytes;
    }

    std::string next_text;
    next_text.reserve(display_bytes);
    for (std::size_t index = 0; index < next_lines.size(); ++index) {
      if (index != 0) next_text.push_back('\n');
      const auto &line = next_lines[index];
      if (line.oversized)
        next_text.append("\xe2\x80\xa6");
      else
        next_text.append(line.utf8);
    }
    lines_.swap(next_lines);
    viewport_text_.swap(next_text);
    selection_.anchor = std::min(selection_.anchor, viewport_text_.size());
    selection_.cursor = std::min(selection_.cursor, viewport_text_.size());
    return true;
  } catch (...) {
    return false;
  }
}

bool LargeDocumentSession::take_update(SessionUpdate *update) {
  if (update == nullptr) return false;
  *update = {};
  ViewCompletion completion;
  bool received = false;
  while (source_.take_completion(&completion)) {
    received = true;
    update->source_error = completion.error;
    if (completion.kind == CompletionKind::view &&
        completion.request_id == pending_view_id_) {
      const bool append = pending_view_append_;
      const std::uint64_t requested_anchor = pending_view_anchor_line_;
      pending_view_id_ = 0;
      if (requested_anchor != desired_first_line_) {
        (void)request_view();
      } else if (completion.error == SourceError::stale_revision) {
        revision_ = completion.document_revision;
        (void)request_view();
      } else if (update_viewport(completion, append)) {
        viewport_first_line_ = requested_anchor;
        update->viewport_changed = true;
        if (lines_.size() < kViewportLines && !completion.range_complete &&
            !completion.index_complete)
          (void)request_view();
      } else if (completion.error == SourceError::out_of_range &&
                 completion.index_complete &&
                 completion.known_line_starts != 0) {
        desired_first_line_ =
            completion.known_line_starts > kViewportLines
                ? completion.known_line_starts - kViewportLines + 1
                : 1;
        (void)request_view();
      }
      if (desired_first_line_ != requested_anchor &&
          pending_view_id_ == 0 && pending_operation_id_ == 0)
        (void)request_view();
    } else if (completion.kind == CompletionKind::save_as &&
               completion.request_id == pending_save_id_) {
      pending_save_id_ = 0;
      update->save_finished = true;
      update->save_result = completion.save_result;
      update->operation_succeeded = completion.save_committed;
      update->save_conflict = completion.save_conflict;
      update->source_changed = completion.source_changed;
      if (completion.save_committed) dirty_ = false;
    } else if (completion.request_id == pending_operation_id_) {
      pending_operation_id_ = 0;
      update->operation = completion.kind;
      update->operation_finished = true;
      update->edit_result = completion.edit.result;
      update->operation_succeeded =
          completion.edit.result == EditResult::applied &&
          completion.error == SourceError::none;
      if (update->operation_succeeded) {
        revision_ = completion.edit.document_revision;
        dirty_ = true;
        if (completion.kind == CompletionKind::edit)
          selection_ = pending_selection_;
        viewport_first_line_ = 0;
        (void)request_view();
      }
    }
    completion = {};
  }
  const SourceProgress current = source_.progress();
  update->source_failed = current.failed;
  if (current.failed) update->source_error = current.error;
  if (!received && !current.failed) return false;
  return received || current.failed;
}

}  // namespace plainroot::editor::prototype
