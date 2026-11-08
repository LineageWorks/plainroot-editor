#include "large_document_source_prototype.hpp"

#include "large_document_piece_table_prototype.hpp"
#include "large_document_source_internal.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

namespace plainroot::editor::prototype {
namespace {

void advance_line_number(char value, bool *previous_was_carriage_return,
                         std::uint64_t *line_number) {
  if (previous_was_carriage_return == nullptr || line_number == nullptr)
    return;
  if (value == '\r') {
    if (*line_number != std::numeric_limits<std::uint64_t>::max())
      ++*line_number;
    *previous_was_carriage_return = true;
  } else if (value == '\n') {
    if (!*previous_was_carriage_return &&
        *line_number != std::numeric_limits<std::uint64_t>::max())
      ++*line_number;
    *previous_was_carriage_return = false;
  } else {
    *previous_was_carriage_return = false;
  }
}

}  // namespace

SourceError LargeDocumentSource::find_next(const Request &request,
                                           ViewCompletion *completion) {
  if (completion == nullptr || editable_ == nullptr)
    return SourceError::io_error;
  const std::string_view needle(request.search_text);
  const std::uint64_t document_bytes = editable_->size_bytes();
  if (needle.empty() || request.search_from > document_bytes)
    return SourceError::out_of_range;

  const std::uint64_t forward_bytes = document_bytes - request.search_from;
  std::uint64_t wrapped_end = 0;
  if (request.search_from > 0) {
    const std::uint64_t overlap = needle.size() - 1;
    wrapped_end = overlap > forward_bytes
                      ? document_bytes
                      : request.search_from + overlap;
  }
  const std::uint64_t wrapped_bytes = wrapped_end;
  const std::uint64_t search_total_bytes =
      wrapped_bytes > std::numeric_limits<std::uint64_t>::max() - forward_bytes
          ? std::numeric_limits<std::uint64_t>::max()
          : forward_bytes + wrapped_bytes;
  {
    std::lock_guard lock(mutex_);
    if (active_find_request_id_ != request.request_id || stop_requested_ ||
        cancel_active_find_)
      return SourceError::cancelled;
    progress_.search_active = true;
    progress_.search_bytes_scanned = 0;
    progress_.search_bytes_total = search_total_bytes;
  }

  std::vector<std::size_t> prefix;
  try {
    prefix.resize(needle.size());
  } catch (...) {
    return SourceError::out_of_memory;
  }
  for (std::size_t index = 1, matched = 0; index < needle.size(); ++index) {
    while (matched > 0 && needle[index] != needle[matched])
      matched = prefix[matched - 1];
    if (needle[index] == needle[matched]) ++matched;
    prefix[index] = matched;
  }

  completion->search_bytes_scanned = 0;
  std::uint64_t last_reported_bytes = 0;
  const auto publish_progress = [&](bool force) {
    constexpr std::uint64_t kProgressIntervalBytes = 1024 * 1024;
    if (!force && completion->search_bytes_scanned - last_reported_bytes <
                      kProgressIntervalBytes)
      return;
    {
      std::lock_guard lock(mutex_);
      if (active_find_request_id_ != request.request_id) return;
      progress_.search_bytes_scanned = completion->search_bytes_scanned;
      progress_.search_bytes_total = search_total_bytes;
    }
    last_reported_bytes = completion->search_bytes_scanned;
    notify_wakeup();
  };
  const auto scan_range = [&](std::uint64_t range_start,
                              std::uint64_t range_end,
                              std::uint64_t start_line,
                              bool wrapped) -> SourceError {
    std::array<char, detail::kScanChunkBytes> buffer{};
    std::size_t matched = 0;
    std::uint64_t byte_offset = range_start;
    std::uint64_t line_number = start_line;
    bool previous_was_carriage_return = false;
    while (byte_offset < range_end) {
      {
        std::lock_guard lock(mutex_);
        if (stop_requested_ || cancel_active_find_ ||
            active_find_request_id_ != request.request_id)
          return SourceError::cancelled;
      }
      const std::size_t requested = static_cast<std::size_t>(
          std::min<std::uint64_t>(buffer.size(), range_end - byte_offset));
      std::size_t bytes_read = 0;
      std::int32_t native_error = 0;
      const SourceError read_error = editable_->read(
          byte_offset, std::span<char>(buffer.data(), requested), &bytes_read,
          &native_error);
      if (read_error != SourceError::none) {
        completion->native_error = native_error;
        return read_error;
      }
      if (bytes_read == 0) return SourceError::io_error;

      for (std::size_t index = 0; index < bytes_read; ++index) {
        const char value = buffer[index];
        ++completion->search_bytes_scanned;
        advance_line_number(value, &previous_was_carriage_return,
                            &line_number);
        while (matched > 0 && value != needle[matched])
          matched = prefix[matched - 1];
        if (value == needle[matched]) ++matched;
        if (matched != needle.size()) continue;

        const std::uint64_t match_end = byte_offset + index + 1;
        const std::uint64_t match_start = match_end - needle.size();
        if ((!wrapped && match_start >= request.search_from) ||
            (wrapped && match_start < request.search_from)) {
          completion->match_found = true;
          completion->match_start = match_start;
          completion->match_end = match_end;
          completion->match_line = line_number;
          publish_progress(true);
          return SourceError::none;
        }
        // Once a wrapped match starts at or after the cursor, no later match
        // can be part of the wrapped prefix.
        if (wrapped) {
          publish_progress(true);
          return SourceError::none;
        }
        matched = prefix[matched - 1];
      }
      byte_offset += bytes_read;
      publish_progress(false);
    }
    return SourceError::none;
  };

  const SourceError forward_error = scan_range(
      request.search_from, document_bytes, request.search_from_line, false);
  if (forward_error != SourceError::none) return forward_error;
  if (!completion->match_found && request.search_from > 0) {
    const SourceError wrapped_error =
        scan_range(0, wrapped_end, 1, true);
    if (wrapped_error != SourceError::none) return wrapped_error;
  }
  publish_progress(true);
  completion->document_revision = document_revision_;
  return SourceError::none;
}

}  // namespace plainroot::editor::prototype
