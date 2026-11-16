#include "large_document_source_internal.hpp"
#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"
#include "large_document_profile.hpp"

#include <chrono>
#include <cstdio>
#include <utility>

namespace plainroot::editor::prototype {

SourceError LargeDocumentSource::process_replace_request(
    const Request &request, ViewCompletion *completion) {
  if (completion == nullptr)
    return SourceError::io_error;
  if (editable_ == nullptr) {
    completion->edit.result = EditResult::not_ready;
    completion->edit.document_revision = document_revision_;
    return SourceError::io_error;
  }
  const SourceProgress previous = progress();
  OversizedLine oversized_line;
  const OversizedEditPlan oversized_plan = plan_oversized_line_edit(
      request.offset, request.remove_bytes, request.inserted, &oversized_line);
  if (oversized_plan == OversizedEditPlan::unsupported) {
    completion->edit.result = EditResult::limit_exceeded;
    completion->edit.document_revision = document_revision_;
    completion->edit.document_bytes = editable_->size_bytes();
    completion->edit.line_count = editable_->line_count();
    completion->edit.line_count_exact = editable_->line_count_exact();
    return SourceError::result_too_large;
  }

  const bool profile = large_document_profile_enabled();
  const auto model_started = std::chrono::steady_clock::now();
  completion->edit = editable_->replace(
      request.offset, request.remove_bytes, request.inserted,
      request.document_revision);
  const double model_ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - model_started)
                              .count();
  completion->document_revision = completion->edit.document_revision;

  double index_ms = 0.0;
  double viewport_ms = 0.0;
  SourceError error = SourceError::io_error;
  switch (completion->edit.result) {
  case EditResult::applied: {
    document_revision_ = completion->edit.document_revision;
    clear_bidi_analysis_cache();
    const auto index_started = std::chrono::steady_clock::now();
    if (oversized_plan == OversizedEditPlan::flat_content) {
      error = repair_flat_oversized_line_edit(oversized_line,
                                              completion->edit,
                                              request.inserted);
    } else if (oversized_plan ==
               OversizedEditPlan::partial_flat_content) {
      error = repair_partial_current_line_edit(
          completion->edit, request.inserted, previous);
      if (error != SourceError::none)
        error = repair_index_after_edit(completion->edit);
    } else if (oversized_plan ==
               OversizedEditPlan::indexed_flat_content) {
      error = repair_indexed_flat_oversized_line_edit(
          oversized_line, completion->edit, request.inserted, previous);
    } else if (oversized_plan == OversizedEditPlan::split_content) {
      error = repair_split_oversized_line_edit(
          oversized_line, completion->edit, request.inserted);
    } else {
      error = repair_index_after_edit(completion->edit);
    }
    index_ms = std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now() - index_started)
                   .count();
    {
      std::lock_guard lock(mutex_);
      progress_.document_revision = document_revision_;
    }

    if (error == SourceError::none && request.first_line != 0 &&
        request.line_count != 0) {
      Request viewport_request;
      viewport_request.kind = Request::Kind::view;
      viewport_request.request_id = request.request_id;
      viewport_request.document_revision = document_revision_;
      viewport_request.first_line = request.first_line;
      viewport_request.line_count = request.line_count;
      viewport_request.window_line = request.window_line;
      viewport_request.window_offset = request.window_offset;
      ViewCompletion viewport;
      viewport.first_line = request.first_line;
      viewport.document_revision = document_revision_;
      const auto viewport_started = std::chrono::steady_clock::now();
      SourceError viewport_error = SourceError::io_error;
      try {
        viewport_error = read_view(viewport_request, &viewport);
      } catch (...) {
        // The edit is already committed to the source. If this optional
        // viewport copy cannot be built, let the session request it separately.
      }
      viewport_ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - viewport_started)
                        .count();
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
    }
    break;
  }
  case EditResult::stale_revision:
    error = SourceError::stale_revision;
    break;
  case EditResult::invalid_text:
    error = SourceError::invalid_text;
    break;
  case EditResult::invalid_range:
    error = SourceError::out_of_range;
    break;
  case EditResult::out_of_memory:
    error = SourceError::out_of_memory;
    break;
  case EditResult::not_ready:
  case EditResult::limit_exceeded:
  case EditResult::no_undo:
  case EditResult::no_redo:
  case EditResult::io_error:
    error = SourceError::io_error;
    break;
  }

  if (profile) {
    const SourceProgress current = progress();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=edit-stages "
                 "model_ms=%.3f index_ms=%.3f viewport_ms=%.3f "
                 "reindex_bytes=%llu pieces=%zu anchors=%zu "
                 "source_bytes=%llu\n",
                 model_ms, index_ms, viewport_ms,
                 static_cast<unsigned long long>(
                     current.last_edit_reindex_bytes),
                 editable_->piece_count(), anchors_.size(),
                 static_cast<unsigned long long>(current.source_size_bytes));
  }
  return error;
}

}  // namespace plainroot::editor::prototype
