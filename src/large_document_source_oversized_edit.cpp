#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace plainroot::editor::prototype {

LargeDocumentSource::OversizedEditPlan
LargeDocumentSource::plan_oversized_line_edit(
    std::uint64_t offset, std::uint64_t remove_bytes,
    std::string_view inserted, OversizedLine *target) const {
  if (editable_ == nullptr || offset > editable_->size_bytes() ||
      remove_bytes > editable_->size_bytes() - offset)
    return OversizedEditPlan::unsupported;
  const std::uint64_t end = offset + remove_bytes;
  const SourceProgress current = progress();
  bool found = false;
  for (const OversizedLine &line : oversized_lines_) {
    const std::uint64_t content_end = line.byte_offset + line.byte_length;
    const bool touches = remove_bytes == 0
                             ? offset >= line.byte_offset &&
                                   offset <= content_end
                             : offset < content_end && end > line.byte_offset;
    if (!touches)
      continue;

    const bool removes_entire_row = remove_bytes != 0 &&
                                    offset <= line.byte_offset &&
                                    end >= line.next_byte_offset;
    if (removes_entire_row)
      continue;

    const bool within_content = offset >= line.byte_offset &&
                                end <= content_end;
    const bool flat_text = inserted.find_first_of("\r\n") ==
                           std::string_view::npos;
    if (!within_content || found)
      return OversizedEditPlan::unsupported;
    found = true;
    if (target != nullptr)
      *target = line;
    if (!current.index_complete || !current.line_count_exact) {
      const bool line_boundary_indexed =
          current.size_known && current.indexed_line_starts > line.line_number &&
          current.bytes_scanned >= line.next_byte_offset;
      if (flat_text && line_boundary_indexed)
        return OversizedEditPlan::indexed_flat_content;
      return OversizedEditPlan::unsupported;
    }
    if (!flat_text)
      return OversizedEditPlan::split_content;
  }
  if (!found && inserted.find_first_of("\r\n") == std::string_view::npos &&
      current.source_size_bytes == editable_->size_bytes() &&
      partial_current_line_edit_range_supported(offset, remove_bytes,
                                                current))
    return OversizedEditPlan::partial_flat_content;
  return found ? OversizedEditPlan::flat_content : OversizedEditPlan::none;
}

LargeDocumentSource::OversizedEditPlan
LargeDocumentSource::plan_oversized_line_history_edit(
    const EditCompletion &change, const SourceProgress &previous,
    OversizedLine *target) const {
  if (editable_ == nullptr || target == nullptr ||
      !previous.index_complete || !previous.line_count_exact ||
      change.change_offset > previous.source_size_bytes ||
      change.removed_bytes >
          previous.source_size_bytes - change.change_offset)
    return OversizedEditPlan::none;

  if (previous.known_line_starts != 0 &&
      change.line_count == previous.known_line_starts - 1) {
    for (const OversizedLine &first : oversized_lines_) {
      if (first.byte_length >
          std::numeric_limits<std::uint64_t>::max() - first.byte_offset)
        continue;
      const std::uint64_t content_end =
          first.byte_offset + first.byte_length;
      if (first.next_byte_offset < content_end ||
          change.change_offset != content_end ||
          change.removed_bytes != first.next_byte_offset - content_end ||
          first.line_number == std::numeric_limits<std::uint64_t>::max())
        continue;
      *target = first;
      return OversizedEditPlan::merge_content;
    }
  }

  if (change.line_count != previous.known_line_starts)
    return OversizedEditPlan::none;

  const std::uint64_t end = change.change_offset + change.removed_bytes;
  bool found = false;
  for (const OversizedLine &line : oversized_lines_) {
    if (line.byte_length >
        std::numeric_limits<std::uint64_t>::max() - line.byte_offset)
      return OversizedEditPlan::unsupported;
    const std::uint64_t content_end = line.byte_offset + line.byte_length;
    const bool touches = change.removed_bytes == 0
                             ? change.change_offset >= line.byte_offset &&
                                   change.change_offset <= content_end
                             : change.change_offset < content_end &&
                                   end > line.byte_offset;
    if (!touches) continue;

    const bool within_content = change.change_offset >= line.byte_offset &&
                                end <= content_end;
    if (!within_content || found)
      return OversizedEditPlan::unsupported;
    found = true;
    *target = line;
  }
  return found ? OversizedEditPlan::flat_content : OversizedEditPlan::none;
}

SourceError LargeDocumentSource::repair_flat_oversized_line_edit(
    const OversizedLine &line, const EditCompletion &change,
    std::string_view inserted) {
  if (editable_ == nullptr || change.removed_bytes > line.byte_length ||
      change.change_offset < line.byte_offset ||
      change.change_offset - line.byte_offset > line.byte_length ||
      change.removed_bytes >
          line.byte_length - (change.change_offset - line.byte_offset))
    return SourceError::io_error;

  const SourceProgress current = progress();
  if (!current.index_complete || !current.line_count_exact ||
      current.source_size_bytes < change.removed_bytes ||
      current.source_size_bytes - change.removed_bytes >
          std::numeric_limits<std::uint64_t>::max() - change.inserted_bytes)
    return SourceError::io_error;
  const std::uint64_t new_size = current.source_size_bytes -
                                 change.removed_bytes + change.inserted_bytes;
  if (new_size != editable_->size_bytes() ||
      editable_->line_count() != current.known_line_starts)
    return SourceError::io_error;

  const std::uint64_t new_line_length = line.byte_length -
                                        change.removed_bytes +
                                        change.inserted_bytes;
  const auto shift_offset = [&change](std::uint64_t old_offset,
                                      std::uint64_t *new_offset) {
    if (new_offset == nullptr) return false;
    if (change.inserted_bytes >= change.removed_bytes) {
      const std::uint64_t delta =
          change.inserted_bytes - change.removed_bytes;
      if (delta > std::numeric_limits<std::uint64_t>::max() - old_offset)
        return false;
      *new_offset = old_offset + delta;
      return true;
    }
    const std::uint64_t delta =
        change.removed_bytes - change.inserted_bytes;
    if (old_offset < delta) return false;
    *new_offset = old_offset - delta;
    return true;
  };

  const auto target = std::lower_bound(
      oversized_lines_.begin(), oversized_lines_.end(), line.line_number,
      [](const OversizedLine &item, std::uint64_t number) {
        return item.line_number < number;
      });
  if (target == oversized_lines_.end() ||
      target->line_number != line.line_number ||
      target->byte_offset != line.byte_offset ||
      target->byte_length != line.byte_length ||
      target->next_byte_offset != line.next_byte_offset)
    return SourceError::io_error;

  std::uint64_t shifted_next = 0;
  if (!shift_offset(line.next_byte_offset, &shifted_next))
    return SourceError::io_error;
  const std::size_t target_index =
      static_cast<std::size_t>(target - oversized_lines_.begin());
  if (new_line_length > kMaximumLineBytes) {
    oversized_lines_[target_index].byte_length = new_line_length;
    oversized_lines_[target_index].next_byte_offset = shifted_next;
    ParagraphSummary summary = line.paragraph_summary;
    const std::uint64_t insertion_offset =
        change.change_offset - line.byte_offset;
    const bool summary_extended =
        change.removed_bytes == 0 &&
        change.inserted_bytes == inserted.size() &&
        summary.try_extend_with_utf8(inserted, insertion_offset == 0);
    if (!summary_extended &&
        !summary.try_retain_base_direction_after_edit(insertion_offset,
                                                      inserted))
      oversized_lines_[target_index].paragraph_summary = {};
    else
      oversized_lines_[target_index].paragraph_summary = summary;
  } else {
    oversized_lines_.erase(oversized_lines_.begin() + target_index);
  }
  for (std::size_t index = target_index + 1;
       index < oversized_lines_.size(); ++index) {
    if (!shift_offset(oversized_lines_[index].byte_offset,
                      &oversized_lines_[index].byte_offset) ||
        !shift_offset(oversized_lines_[index].next_byte_offset,
                      &oversized_lines_[index].next_byte_offset))
      return SourceError::io_error;
  }
  for (Anchor &anchor : anchors_) {
    if (anchor.byte_offset >= line.next_byte_offset &&
        !shift_offset(anchor.byte_offset, &anchor.byte_offset))
      return SourceError::io_error;
  }
  if (current_line_start_ >= line.next_byte_offset &&
      !shift_offset(current_line_start_, &current_line_start_))
    return SourceError::io_error;

  scan_offset_ = new_size;
  {
    std::lock_guard lock(mutex_);
    progress_.document_revision = document_revision_;
    progress_.bytes_scanned = new_size;
    progress_.source_size_bytes = new_size;
    progress_.known_line_starts = editable_->line_count();
    progress_.indexed_line_starts = editable_->line_count();
    progress_.oversized_line_count = oversized_lines_.size();
    progress_.last_edit_reindex_bytes = 0;
    progress_.sparse_index_bytes = index_storage_bytes();
    progress_.line_count_exact = true;
    progress_.index_complete = true;
  }
  condition_.notify_all();
  return SourceError::none;
}

}  // namespace plainroot::editor::prototype
