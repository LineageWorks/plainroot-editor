#include "large_document_source_internal.hpp"
#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <span>

namespace plainroot::editor::prototype {
using detail::accept_utf8_byte;
using detail::kScanChunkBytes;

SourceError LargeDocumentSource::read_view(const Request &request,
                                           ViewCompletion *completion) {
  if (completion == nullptr)
    return SourceError::io_error;

  const SourceProgress current_progress = progress();
  const std::uint64_t known_lines = current_progress.known_line_starts;
  completion->known_line_starts = known_lines;
  completion->indexed_line_starts = current_progress.indexed_line_starts;
  completion->line_count_exact = current_progress.line_count_exact;
  completion->index_complete = current_progress.index_complete;
  if (request.document_revision != document_revision_) {
    completion->document_revision = document_revision_;
    return SourceError::stale_revision;
  }
  if (request.first_line > known_lines && current_progress.line_count_exact)
    return SourceError::out_of_range;
  if (request.first_line > current_progress.indexed_line_starts &&
      !current_progress.index_complete)
    return SourceError::out_of_range;
  const std::uint64_t last_requested =
      request.first_line + static_cast<std::uint64_t>(request.line_count) - 1;
  const std::uint64_t available_lines = current_progress.line_count_exact
                                            ? known_lines
                                            : current_progress.indexed_line_starts;
  const std::uint64_t last_line = std::min(last_requested, available_lines);
  completion->range_complete = last_line == last_requested ||
                               (current_progress.line_count_exact &&
                                last_line == known_lines);

  const auto anchor_after =
      std::upper_bound(anchors_.begin(), anchors_.end(), request.first_line,
                       [](std::uint64_t line, const Anchor &anchor) {
                         return line < anchor.line_number;
                       });
  if (anchor_after == anchors_.begin())
    return SourceError::io_error;
  const Anchor anchor = *(anchor_after - 1);

  std::int32_t native_error = 0;
  std::uint64_t byte_offset = anchor.byte_offset;
  for (std::uint64_t line_number = anchor.line_number;; ++line_number) {
    std::string text;
    std::uint64_t next_byte_offset = byte_offset;
    const SourceError error =
        read_line(byte_offset, &text, &next_byte_offset, &native_error,
                  line_number >= request.first_line);
    if (error != SourceError::none) {
      completion->native_error = native_error;
      completion->lines.clear();
      return error;
    }

    if (line_number >= request.first_line) {
      std::size_t current_bytes = 0;
      for (const auto &line : completion->lines)
        current_bytes += line.utf8.size();
      if (text.size() > kMaximumResultBytes - current_bytes) {
        completion->lines.clear();
        return SourceError::result_too_large;
      }
      completion->lines.push_back(
          {line_number, byte_offset, std::move(text)});
    }
    byte_offset = next_byte_offset;
    if (line_number == last_line)
      break;
  }
  return completion->lines.empty() ? SourceError::out_of_range
                                   : SourceError::none;
}

SourceError LargeDocumentSource::read_line(std::uint64_t byte_offset,
                                           std::string *line,
                                           std::uint64_t *next_byte_offset,
                                           std::int32_t *native_error,
                                           bool retain_text) {
  if (line == nullptr || next_byte_offset == nullptr)
    return SourceError::io_error;
  line->clear();
  if (editable_ == nullptr || byte_offset > editable_->size_bytes())
    return SourceError::out_of_range;

  std::array<char, kScanChunkBytes> buffer{};
  std::uint64_t buffer_offset = byte_offset;
  bool pending_carriage_return = false;
  std::uint64_t carriage_return_offset = 0;
  std::uint32_t codepoint = 0;
  std::uint32_t minimum = 0;
  std::uint8_t remaining = 0;

  while (true) {
    std::size_t bytes_read = 0;
    if (buffer_offset == editable_->size_bytes()) {
      if (remaining != 0)
        return SourceError::invalid_text;
      *next_byte_offset = pending_carriage_return
                              ? carriage_return_offset + 1
                              : buffer_offset;
      return SourceError::none;
    }
    const SourceError read_error = editable_->read(
        buffer_offset, buffer, &bytes_read, native_error);
    if (read_error != SourceError::none || bytes_read == 0)
      return read_error == SourceError::none ? SourceError::io_error
                                             : read_error;

    for (std::size_t index = 0; index < bytes_read; ++index) {
      const auto value = static_cast<unsigned char>(buffer[index]);
      const std::uint64_t offset = buffer_offset + index;
      if (value == 0)
        return SourceError::invalid_text;
      if (!accept_utf8_byte(value, &codepoint, &minimum, &remaining))
        return SourceError::invalid_text;

      if (pending_carriage_return) {
        if (value == '\n') {
          *next_byte_offset = offset + 1;
          return SourceError::none;
        }
        *next_byte_offset = offset;
        return SourceError::none;
      }

      if (value == '\r') {
        pending_carriage_return = true;
        carriage_return_offset = offset;
      } else if (value == '\n') {
        *next_byte_offset = offset + 1;
        return SourceError::none;
      } else {
        if (retain_text) {
          if (line->size() >= kMaximumLineBytes)
            return SourceError::line_too_large;
          line->push_back(static_cast<char>(value));
        }
      }
    }
    buffer_offset += bytes_read;
  }
}

bool LargeDocumentSource::seek_absolute(std::uint64_t byte_offset,
                                        std::int32_t *native_error) {
  if (byte_offset >
      static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    return false;
  std::uint64_t position = 0;
  return reader_.seek(static_cast<std::int64_t>(byte_offset),
                      plainroot::core::stream::SeekOrigin::begin, position,
                      native_error) == PLAINROOT_CORE_STREAM_OK &&
         position == byte_offset;
}

} // namespace plainroot::editor::prototype
