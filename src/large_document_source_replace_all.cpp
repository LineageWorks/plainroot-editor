#include "large_document_source_internal.hpp"
#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"

#include <algorithm>
#include <limits>
#include <mutex>
#include <string_view>

namespace plainroot::editor::prototype {

SourceError LargeDocumentSource::process_replace_all_request(
    const Request &request, ViewCompletion *completion) {
  if (completion == nullptr || editable_ == nullptr)
    return SourceError::io_error;

  const std::string_view needle(request.search_text);
  const std::uint64_t document_bytes = editable_->size_bytes();
  {
    std::lock_guard lock(mutex_);
    if (active_find_request_id_ != request.request_id || stop_requested_ ||
        cancel_active_find_)
      return SourceError::cancelled;
    progress_.search_active = true;
    progress_.search_bytes_scanned = 0;
    progress_.search_bytes_total = document_bytes;
  }

  completion->search_bytes_scanned = 0;
  std::uint64_t last_reported = 0;
  bool cancelled = false;
  const auto report_progress = [&](std::uint64_t scanned,
                                   std::uint64_t total) {
    bool should_wake = false;
    {
      std::lock_guard lock(mutex_);
      if (active_find_request_id_ != request.request_id || stop_requested_ ||
          cancel_active_find_) {
        cancelled = true;
        return false;
      }
      constexpr std::uint64_t interval = 1024 * 1024;
      if (scanned == 0 || scanned == total || scanned - last_reported >= interval) {
        progress_.search_bytes_scanned = scanned;
        progress_.search_bytes_total = total;
        last_reported = scanned;
        should_wake = true;
      }
    }
    completion->search_bytes_scanned = scanned;
    if (should_wake) notify_wakeup();
    return true;
  };
  const auto commit_gate = [&] {
    std::lock_guard lock(mutex_);
    if (active_find_request_id_ != request.request_id || stop_requested_ ||
        cancel_active_find_) {
      cancelled = true;
      return false;
    }
    /* A cancellation arriving after this gate is too late: the worker has
     * finished all fallible preparation and is entering the atomic commit. */
    active_find_request_id_ = 0;
    cancel_active_find_ = false;
    return true;
  };

  completion->edit = editable_->replace_all(
      needle, request.inserted, request.document_revision, report_progress,
      commit_gate, &cancelled, &completion->native_error);
  if (cancelled) return SourceError::cancelled;

  {
    std::lock_guard lock(mutex_);
    if (active_find_request_id_ == request.request_id)
      active_find_request_id_ = 0;
  }
  completion->document_revision = completion->edit.document_revision;
  completion->match_found = completion->edit.match_count != 0;
  if (completion->edit.result != EditResult::applied) {
    switch (completion->edit.result) {
    case EditResult::stale_revision:
      return SourceError::stale_revision;
    case EditResult::invalid_text:
      return SourceError::invalid_text;
    case EditResult::invalid_range:
      return SourceError::out_of_range;
    case EditResult::out_of_memory:
      return SourceError::out_of_memory;
    case EditResult::limit_exceeded:
      return SourceError::result_too_large;
    case EditResult::applied:
    case EditResult::not_ready:
    case EditResult::no_undo:
    case EditResult::no_redo:
    case EditResult::io_error:
      return SourceError::io_error;
    }
  }

  if (completion->edit.no_op) return SourceError::none;
  document_revision_ = completion->edit.document_revision;
  clear_bidi_analysis_cache();
  const SourceError index_error = reset_index_after_revert();
  if (index_error != SourceError::none) return index_error;

  Request viewport_request;
  viewport_request.kind = Request::Kind::view;
  viewport_request.request_id = request.request_id;
  viewport_request.document_revision = document_revision_;
  viewport_request.first_line = request.first_line;
  viewport_request.line_count = request.line_count;
  ViewCompletion viewport;
  viewport.first_line = request.first_line;
  viewport.document_revision = document_revision_;
  const SourceError viewport_error = read_view(viewport_request, &viewport);
  if (viewport_error == SourceError::none && !viewport.lines.empty()) {
    completion->viewport_included = true;
    completion->first_line = request.first_line;
    completion->known_line_starts = viewport.known_line_starts;
    completion->indexed_line_starts = viewport.indexed_line_starts;
    completion->line_count_exact = viewport.line_count_exact;
    completion->index_complete = viewport.index_complete;
    completion->range_complete = viewport.range_complete;
    completion->lines = std::move(viewport.lines);
  }
  return SourceError::none;
}

}  // namespace plainroot::editor::prototype
