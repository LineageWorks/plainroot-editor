#include "large_document_source_internal.hpp"
#include "large_document_piece_table_prototype.hpp"

#include <limits>

namespace plainroot::editor::prototype {
using detail::scanned_current_line_bytes;

bool LargeDocumentSource::partial_current_line_edit_range_supported(
    std::uint64_t offset, std::uint64_t remove_bytes,
    const SourceProgress &previous) const {
  if (editable_ == nullptr || previous.index_complete ||
      previous.line_count_exact || !previous.size_known ||
      previous.bytes_scanned != scan_offset_ ||
      previous.bytes_scanned > previous.source_size_bytes ||
      current_line_start_ > scan_offset_ ||
      previous.indexed_line_starts != next_line_number_)
    return false;

  const std::uint64_t scanned_line_bytes = scanned_current_line_bytes(
      scan_offset_, current_line_start_, pending_carriage_return_,
      utf8_minimum_, utf8_remaining_);
  if (scanned_line_bytes <= kMaximumLineBytes ||
      scanned_line_bytes >
          std::numeric_limits<std::uint64_t>::max() - current_line_start_)
    return false;

  const std::uint64_t scanned_line_end =
      current_line_start_ + scanned_line_bytes;
  return offset >= current_line_start_ && offset <= scanned_line_end &&
         remove_bytes <= scanned_line_end - offset;
}

SourceError LargeDocumentSource::repair_partial_current_line_edit(
    const EditCompletion &change, std::string_view inserted,
    const SourceProgress &previous) {
  if (editable_ == nullptr || inserted.size() != change.inserted_bytes ||
      inserted.find_first_of("\r\n") != std::string_view::npos ||
      !partial_current_line_edit_range_supported(
          change.change_offset, change.removed_bytes, previous) ||
      change.line_count_exact ||
      change.line_count != previous.known_line_starts ||
      editable_->line_count() != change.line_count ||
      change.removed_bytes > previous.source_size_bytes ||
      previous.source_size_bytes - change.removed_bytes >
          std::numeric_limits<std::uint64_t>::max() - inserted.size() ||
      editable_->size_bytes() != previous.source_size_bytes -
                                     change.removed_bytes + inserted.size() ||
      change.change_offset >
          std::numeric_limits<std::uint64_t>::max() -
              change.removed_bytes)
    return SourceError::io_error;

  const std::uint64_t old_edit_end =
      change.change_offset + change.removed_bytes;
  const std::uint64_t bytes_before_scan_end =
      previous.bytes_scanned - change.removed_bytes;
  if (inserted.size() >
      std::numeric_limits<std::uint64_t>::max() - bytes_before_scan_end)
    return SourceError::io_error;
  const std::uint64_t next_scan_offset =
      bytes_before_scan_end + inserted.size();

  if (pending_carriage_return_ && carriage_return_offset_ >= old_edit_end) {
    const std::uint64_t removed = change.removed_bytes;
    if (inserted.size() >= removed) {
      const std::uint64_t delta = inserted.size() - removed;
      if (delta > std::numeric_limits<std::uint64_t>::max() -
                      carriage_return_offset_)
        return SourceError::io_error;
      carriage_return_offset_ += delta;
    } else {
      const std::uint64_t delta = removed - inserted.size();
      if (delta > carriage_return_offset_)
        return SourceError::io_error;
      carriage_return_offset_ -= delta;
    }
  }

  current_line_summary_builder_.invalidate_after_edit(
      change.change_offset - current_line_start_);
  scan_offset_ = next_scan_offset;
  editable_->set_known_line_count(next_line_number_);
  {
    std::lock_guard lock(mutex_);
    progress_.document_revision = change.document_revision;
    progress_.bytes_scanned = scan_offset_;
    progress_.last_edit_reindex_bytes = 0;
    progress_.source_size_bytes = editable_->size_bytes();
    progress_.known_line_starts = next_line_number_;
    progress_.indexed_line_starts = next_line_number_;
    progress_.line_count_exact = false;
    progress_.index_complete = false;
    progress_.failed = false;
    progress_.error = SourceError::none;
    progress_.native_error = 0;
  }
  condition_.notify_all();
  return SourceError::none;
}

}  // namespace plainroot::editor::prototype
