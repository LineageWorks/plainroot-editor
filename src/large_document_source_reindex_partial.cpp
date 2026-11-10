#include "large_document_source_internal.hpp"
#include "large_document_piece_table_prototype.hpp"

#include <algorithm>

namespace plainroot::editor::prototype {

SourceError LargeDocumentSource::restart_partial_index_after_edit(
    const EditCompletion &change, const SourceProgress &previous) {
  const auto fail = [this](SourceError error) {
    publish_failure(error, 0);
    return error;
  };
  if (editable_ == nullptr || anchors_.empty() ||
      change.change_offset > previous.bytes_scanned ||
      change.removed_bytes > previous.bytes_scanned - change.change_offset)
    return fail(SourceError::io_error);

  const auto anchor_after = std::upper_bound(
      anchors_.begin(), anchors_.end(), change.change_offset,
      [](std::uint64_t offset, const Anchor &anchor) {
        return offset < anchor.byte_offset;
      });
  if (anchor_after == anchors_.begin()) return fail(SourceError::io_error);

  const auto anchor = anchor_after - 1;
  const std::size_t anchor_index =
      static_cast<std::size_t>(anchor - anchors_.begin());
  const std::uint64_t restart_line = anchor->line_number;
  const std::uint64_t restart_offset = anchor->byte_offset;
  anchors_.erase(anchors_.begin() + static_cast<std::ptrdiff_t>(anchor_index + 1),
                 anchors_.end());

  const auto oversized_after = std::lower_bound(
      oversized_lines_.begin(), oversized_lines_.end(), restart_line,
      [](const OversizedLine &line, std::uint64_t line_number) {
        return line.line_number < line_number;
      });
  oversized_lines_.erase(oversized_after, oversized_lines_.end());

  scan_offset_ = restart_offset;
  current_line_start_ = restart_offset;
  current_line_summary_builder_.reset();
  next_line_number_ = restart_line;
  carriage_return_offset_ = 0;
  utf8_codepoint_ = 0;
  utf8_minimum_ = 0;
  utf8_remaining_ = 0;
  pending_carriage_return_ = false;
  editable_->set_known_line_count(restart_line);

  {
    std::lock_guard lock(mutex_);
    progress_.bytes_scanned = restart_offset;
    progress_.known_line_starts = restart_line;
    progress_.indexed_line_starts = restart_line;
    progress_.line_count_exact = false;
    progress_.index_complete = false;
    progress_.source_size_bytes = editable_->size_bytes();
    progress_.size_known = true;
    progress_.oversized_line_count = oversized_lines_.size();
    progress_.sparse_index_bytes = index_storage_bytes();
  }
  condition_.notify_all();
  return SourceError::none;
}

}  // namespace plainroot::editor::prototype
