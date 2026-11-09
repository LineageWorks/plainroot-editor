#include "large_document_source_internal.hpp"
#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <span>
#include <vector>

namespace plainroot::editor::prototype {

SourceError LargeDocumentSource::process_replace_all_request(
    const Request &request, ViewCompletion *completion) {
  if (completion == nullptr || editable_ == nullptr)
    return SourceError::io_error;

  const std::string_view needle(request.search_text);
  const std::uint64_t document_bytes = editable_->size_bytes();
  std::vector<std::size_t> prefix;
  std::vector<std::uint64_t> offsets;
  try {
    prefix.resize(needle.size());
    const std::uint64_t possible = document_bytes / needle.size();
    offsets.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(
        possible, LargeDocumentPieceTable::kMaximumReplaceAllMatches)));
  } catch (...) {
    completion->edit.result = EditResult::out_of_memory;
    completion->edit.document_revision = document_revision_;
    return SourceError::out_of_memory;
  }
  for (std::size_t index = 1, matched = 0; index < needle.size(); ++index) {
    while (matched > 0 && needle[index] != needle[matched])
      matched = prefix[matched - 1];
    if (needle[index] == needle[matched]) ++matched;
    prefix[index] = matched;
  }

  {
    std::lock_guard lock(mutex_);
    if (active_find_request_id_ != request.request_id || stop_requested_ ||
        cancel_active_find_)
      return SourceError::cancelled;
    progress_.search_active = true;
    progress_.search_bytes_scanned = 0;
    progress_.search_bytes_total = document_bytes;
  }

  std::array<char, detail::kScanChunkBytes> buffer{};
  std::size_t matched = 0;
  std::uint64_t byte_offset = 0;
  std::uint64_t last_reported = 0;
  const auto publish_progress = [&](bool force) {
    constexpr std::uint64_t interval = 1024 * 1024;
    if (!force && completion->search_bytes_scanned - last_reported < interval)
      return;
    {
      std::lock_guard lock(mutex_);
      if (active_find_request_id_ != request.request_id) return;
      progress_.search_bytes_scanned = completion->search_bytes_scanned;
      progress_.search_bytes_total = document_bytes;
    }
    last_reported = completion->search_bytes_scanned;
    notify_wakeup();
  };

  while (byte_offset < document_bytes) {
    {
      std::lock_guard lock(mutex_);
      if (stop_requested_ || cancel_active_find_ ||
          active_find_request_id_ != request.request_id)
        return SourceError::cancelled;
    }
    const std::size_t requested = static_cast<std::size_t>(
        std::min<std::uint64_t>(buffer.size(), document_bytes - byte_offset));
    std::size_t bytes_read = 0;
    std::int32_t native_error = 0;
    const SourceError read_error = editable_->read(
        byte_offset, std::span<char>(buffer.data(), requested), &bytes_read,
        &native_error);
    if (read_error != SourceError::none || bytes_read == 0) {
      completion->native_error = native_error;
      completion->edit.result = EditResult::io_error;
      completion->edit.document_revision = document_revision_;
      return read_error == SourceError::none ? SourceError::io_error
                                             : read_error;
    }

    for (std::size_t index = 0; index < bytes_read; ++index) {
      const char value = buffer[index];
      ++completion->search_bytes_scanned;
      while (matched > 0 && value != needle[matched])
        matched = prefix[matched - 1];
      if (value == needle[matched]) ++matched;
      if (matched != needle.size()) continue;
      const std::uint64_t match_end = byte_offset + index + 1;
      offsets.push_back(match_end - needle.size());
      if (offsets.size() > LargeDocumentPieceTable::kMaximumReplaceAllMatches) {
        completion->edit.result = EditResult::limit_exceeded;
        completion->edit.document_revision = document_revision_;
        completion->edit.document_bytes = document_bytes;
        return SourceError::result_too_large;
      }
      matched = 0;
    }
    byte_offset += bytes_read;
    publish_progress(false);
  }
  completion->search_bytes_scanned = document_bytes;
  publish_progress(true);

  {
    std::lock_guard lock(mutex_);
    if (stop_requested_ || cancel_active_find_ ||
        active_find_request_id_ != request.request_id)
      return SourceError::cancelled;
    completion->edit = editable_->replace_all(
        offsets, needle.size(), request.inserted, request.document_revision);
    active_find_request_id_ = 0;
    cancel_active_find_ = false;
  }
  completion->document_revision = completion->edit.document_revision;
  completion->match_found = !offsets.empty();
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
  const SourceError index_error = reset_index_after_revert();
  if (index_error != SourceError::none) return index_error;

  Request viewport_request;
  viewport_request.kind = Request::Kind::view;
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
