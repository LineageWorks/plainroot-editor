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

  std::array<char, detail::kScanChunkBytes> buffer{};
  std::size_t matched = 0;
  std::uint64_t byte_offset = 0;
  std::uint64_t line_number = 1;
  std::uint64_t wrapped_start = 0;
  std::uint64_t wrapped_line = 0;
  bool previous_was_carriage_return = false;
  bool wrapped_match_found = false;
  while (byte_offset < document_bytes) {
    {
      std::lock_guard lock(mutex_);
      if (stop_requested_) return SourceError::cancelled;
    }
    const std::size_t requested = static_cast<std::size_t>(
        std::min<std::uint64_t>(buffer.size(), document_bytes - byte_offset));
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
      advance_line_number(value, &previous_was_carriage_return, &line_number);
      while (matched > 0 && value != needle[matched])
        matched = prefix[matched - 1];
      if (value == needle[matched]) ++matched;
      if (matched != needle.size()) continue;

      const std::uint64_t match_end = byte_offset + index + 1;
      const std::uint64_t match_start = match_end - needle.size();
      if (match_start >= request.search_from) {
        completion->match_found = true;
        completion->match_start = match_start;
        completion->match_end = match_end;
        completion->match_line = line_number;
        completion->document_revision = document_revision_;
        return SourceError::none;
      }
      if (!wrapped_match_found) {
        wrapped_match_found = true;
        wrapped_start = match_start;
        wrapped_line = line_number;
      }
      matched = prefix[matched - 1];
    }
    byte_offset += bytes_read;
  }

  if (wrapped_match_found) {
    completion->match_found = true;
    completion->match_start = wrapped_start;
    completion->match_end = wrapped_start + needle.size();
    completion->match_line = wrapped_line;
  }
  completion->document_revision = document_revision_;
  return SourceError::none;
}

}  // namespace plainroot::editor::prototype
