#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"

namespace plainroot::editor::prototype {

SourceError LargeDocumentSource::reset_index_after_revert() {
  if (editable_ == nullptr)
    return SourceError::io_error;

  anchors_.clear();
  oversized_lines_.clear();
  try {
    anchors_.push_back({1, 0});
  } catch (...) {
    publish_failure(SourceError::index_budget_exceeded, 0);
    return SourceError::index_budget_exceeded;
  }

  scan_offset_ = 0;
  current_line_start_ = 0;
  current_line_summary_builder_.reset();
  next_line_number_ = 1;
  carriage_return_offset_ = 0;
  utf8_codepoint_ = 0;
  utf8_minimum_ = 0;
  utf8_remaining_ = 0;
  pending_carriage_return_ = false;
  editable_->set_known_line_count(1);

  {
    std::lock_guard lock(mutex_);
    progress_.document_revision = document_revision_;
    progress_.bytes_scanned = 0;
    progress_.source_size_bytes = editable_->size_bytes();
    progress_.known_line_starts = 1;
    progress_.indexed_line_starts = 1;
    progress_.oversized_line_count = 0;
    progress_.sparse_index_bytes = index_storage_bytes();
    progress_.size_known = true;
    progress_.line_count_exact = false;
    progress_.index_complete = false;
  }
  condition_.notify_all();
  return SourceError::none;
}

}  // namespace plainroot::editor::prototype
