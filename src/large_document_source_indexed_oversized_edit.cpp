#include "large_document_piece_table_prototype.hpp"
#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <iterator>
#include <limits>
#include <utility>

namespace plainroot::editor::prototype {

SourceError LargeDocumentSource::repair_indexed_flat_oversized_line_edit(
    const OversizedLine &line, const EditCompletion &change,
    std::string_view inserted, const SourceProgress &previous) {
  if (editable_ == nullptr || previous.index_complete ||
      previous.line_count_exact || !previous.size_known ||
      previous.indexed_line_starts <= line.line_number ||
      previous.bytes_scanned < line.next_byte_offset ||
      scan_offset_ != previous.bytes_scanned ||
      current_line_start_ < line.next_byte_offset ||
      change.inserted_bytes != inserted.size() ||
      inserted.find_first_of("\r\n") != std::string_view::npos ||
      change.change_offset < line.byte_offset ||
      line.byte_length >
          std::numeric_limits<std::uint64_t>::max() - line.byte_offset)
    return SourceError::io_error;

  const std::uint64_t content_end = line.byte_offset + line.byte_length;
  if (change.change_offset > content_end ||
      change.removed_bytes > content_end - change.change_offset ||
      previous.source_size_bytes < change.removed_bytes ||
      previous.source_size_bytes - change.removed_bytes >
          std::numeric_limits<std::uint64_t>::max() - change.inserted_bytes)
    return SourceError::io_error;

  const std::uint64_t new_size =
      previous.source_size_bytes - change.removed_bytes + change.inserted_bytes;
  if (editable_->size_bytes() != new_size)
    return SourceError::io_error;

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

  const auto shift_offset = [&change](std::uint64_t old_offset,
                                      std::uint64_t *new_offset) {
    if (new_offset == nullptr)
      return false;
    if (change.inserted_bytes >= change.removed_bytes) {
      const std::uint64_t delta = change.inserted_bytes - change.removed_bytes;
      if (delta > std::numeric_limits<std::uint64_t>::max() - old_offset)
        return false;
      *new_offset = old_offset + delta;
      return true;
    }
    const std::uint64_t delta = change.removed_bytes - change.inserted_bytes;
    if (old_offset < delta)
      return false;
    *new_offset = old_offset - delta;
    return true;
  };

  std::uint64_t shifted_next = 0;
  std::uint64_t shifted_scan_offset = 0;
  std::uint64_t shifted_current_line_start = 0;
  std::uint64_t shifted_carriage_return_offset = carriage_return_offset_;
  if (!shift_offset(line.next_byte_offset, &shifted_next) ||
      !shift_offset(scan_offset_, &shifted_scan_offset) ||
      !shift_offset(current_line_start_, &shifted_current_line_start) ||
      (pending_carriage_return_ &&
       !shift_offset(carriage_return_offset_, &shifted_carriage_return_offset)))
    return SourceError::io_error;

  for (auto iterator = std::next(target); iterator != oversized_lines_.end();
       ++iterator) {
    std::uint64_t ignored = 0;
    if (iterator->byte_offset < line.next_byte_offset ||
        iterator->next_byte_offset < line.next_byte_offset ||
        !shift_offset(iterator->byte_offset, &ignored) ||
        !shift_offset(iterator->next_byte_offset, &ignored))
      return SourceError::io_error;
  }
  for (const Anchor &anchor : anchors_) {
    if (anchor.byte_offset >= line.next_byte_offset) {
      std::uint64_t ignored = 0;
      if (!shift_offset(anchor.byte_offset, &ignored))
        return SourceError::io_error;
    }
  }

  const std::size_t target_index =
      static_cast<std::size_t>(target - oversized_lines_.begin());
  const std::uint64_t new_line_length =
      line.byte_length - change.removed_bytes + change.inserted_bytes;
  ParagraphSummary summary = line.paragraph_summary;
  const std::uint64_t insertion_offset =
      change.change_offset - line.byte_offset;
  const bool summary_extended =
      change.removed_bytes == 0 && change.inserted_bytes == inserted.size() &&
      summary.try_extend_with_utf8(inserted, insertion_offset == 0);
  if (!summary_extended &&
      !summary.try_retain_base_direction_after_edit(insertion_offset, inserted))
    summary = {};

  for (std::size_t index = target_index + 1; index < oversized_lines_.size();
       ++index) {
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
  if (new_line_length > kMaximumLineBytes) {
    oversized_lines_[target_index].byte_length = new_line_length;
    oversized_lines_[target_index].next_byte_offset = shifted_next;
    oversized_lines_[target_index].paragraph_summary = std::move(summary);
  } else {
    oversized_lines_.erase(oversized_lines_.begin() + target_index);
  }

  scan_offset_ = shifted_scan_offset;
  current_line_start_ = shifted_current_line_start;
  if (pending_carriage_return_)
    carriage_return_offset_ = shifted_carriage_return_offset;
  {
    std::lock_guard lock(mutex_);
    progress_.document_revision = document_revision_;
    progress_.bytes_scanned = scan_offset_;
    progress_.source_size_bytes = new_size;
    progress_.last_edit_reindex_bytes = 0;
    progress_.oversized_line_count = oversized_lines_.size();
    progress_.sparse_index_bytes = index_storage_bytes();
  }
  condition_.notify_all();
  return SourceError::none;
}

} // namespace plainroot::editor::prototype
