#include "large_document_source_internal.hpp"
#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <array>
#include <span>
#include <utility>

namespace plainroot::editor::prototype {
using detail::accept_utf8_byte;
using detail::add_would_overflow;
using detail::kScanChunkBytes;
using detail::kSparseIndexBudgetBytes;
using detail::kSparseLineStride;
using detail::map_stream_error;
using StreamResult = plainroot_core_stream_result_v1;

bool LargeDocumentSource::open_source() {
  std::int32_t native_error = 0;
  const StreamResult opened =
      plainroot::core::stream::Reader::open_file(path_, reader_, &native_error);
  if (opened != PLAINROOT_CORE_STREAM_OK) {
    publish_failure(map_stream_error(opened), native_error);
    return false;
  }

  plainroot::core::stream::Info info;
  const StreamResult info_result = reader_.info(info, &native_error);
  if (info_result != PLAINROOT_CORE_STREAM_OK || !info.seekable()) {
    publish_failure(info_result == PLAINROOT_CORE_STREAM_OK
                        ? SourceError::io_error
                        : map_stream_error(info_result),
                    native_error);
    return false;
  }

  std::array<std::byte, 3> signature{};
  std::size_t signature_size = 0;
  while (signature_size < signature.size()) {
    std::size_t bytes_read = 0;
    const StreamResult result =
        reader_.read(std::span<std::byte>(signature).subspan(signature_size),
                     bytes_read, &native_error);
    if (result == PLAINROOT_CORE_STREAM_END_OF_STREAM)
      break;
    if (result != PLAINROOT_CORE_STREAM_OK || bytes_read == 0) {
      publish_failure(result == PLAINROOT_CORE_STREAM_OK
                          ? SourceError::io_error
                          : map_stream_error(result),
                      native_error);
      return false;
    }
    signature_size += bytes_read;
  }

  const bool has_utf8_bom =
      signature_size == 3 && signature[0] == std::byte{0xef} &&
      signature[1] == std::byte{0xbb} && signature[2] == std::byte{0xbf};
  scan_offset_ = has_utf8_bom ? 3 : 0;
  if (!seek_absolute(scan_offset_, &native_error)) {
    publish_failure(SourceError::io_error, native_error);
    return false;
  }

  try {
    anchors_.push_back({1, scan_offset_});
  } catch (...) {
    publish_failure(SourceError::index_budget_exceeded, 0);
    return false;
  }

  {
    std::lock_guard lock(mutex_);
    progress_.source_size_bytes = info.size_bytes;
    progress_.size_known = info.size_known();
    progress_.bytes_scanned = scan_offset_;
    progress_.known_line_starts = 1;
    progress_.sparse_index_bytes = anchors_.capacity() * sizeof(Anchor);
  }
  condition_.notify_all();
  return true;
}

bool LargeDocumentSource::scan_chunk() {
  std::array<std::byte, kScanChunkBytes> buffer{};
  std::size_t bytes_read = 0;
  std::int32_t native_error = 0;
  const StreamResult result = reader_.read(buffer, bytes_read, &native_error);
  if (result == PLAINROOT_CORE_STREAM_END_OF_STREAM) {
    if (utf8_remaining_ != 0) {
      publish_failure(SourceError::invalid_text, 0);
      return false;
    }
    if (pending_carriage_return_) {
      pending_carriage_return_ = false;
      begin_line(scan_offset_);
      if (scan_failed_)
        return false;
    }
    {
      std::lock_guard lock(mutex_);
      progress_.bytes_scanned = scan_offset_;
      progress_.known_line_starts = next_line_number_;
      progress_.sparse_index_bytes = anchors_.capacity() * sizeof(Anchor);
      progress_.line_count_exact = true;
    }
    condition_.notify_all();
    return true;
  }
  if (result != PLAINROOT_CORE_STREAM_OK || bytes_read == 0) {
    publish_failure(result == PLAINROOT_CORE_STREAM_OK
                        ? SourceError::io_error
                        : map_stream_error(result),
                    native_error);
    return false;
  }

  const std::uint64_t chunk_offset = scan_offset_;
  if (add_would_overflow(scan_offset_, bytes_read)) {
    publish_failure(SourceError::io_error, 0);
    return false;
  }
  scan_offset_ += bytes_read;
  for (std::size_t index = 0; index < bytes_read; ++index) {
    const auto value = static_cast<unsigned char>(buffer[index]);
    const std::uint64_t offset = chunk_offset + index;
    if (value == 0) {
      publish_failure(SourceError::invalid_text, 0);
      return false;
    }
    if (!accept_utf8_byte(value, &utf8_codepoint_, &utf8_minimum_,
                          &utf8_remaining_)) {
      publish_failure(SourceError::invalid_text, 0);
      return false;
    }

    if (pending_carriage_return_) {
      if (value == '\n') {
        pending_carriage_return_ = false;
        begin_line(offset + 1);
        continue;
      }
      pending_carriage_return_ = false;
      begin_line(offset);
      if (scan_failed_)
        return false;
    }

    if (value == '\r')
      pending_carriage_return_ = true;
    else if (value == '\n')
      begin_line(offset + 1);
    if (scan_failed_)
      return false;
  }

  {
    std::lock_guard lock(mutex_);
    progress_.bytes_scanned = scan_offset_;
    progress_.known_line_starts = next_line_number_;
    progress_.sparse_index_bytes = anchors_.capacity() * sizeof(Anchor);
  }
  condition_.notify_all();
  return true;
}

void LargeDocumentSource::begin_line(std::uint64_t byte_offset) {
  if (scan_failed_)
    return;
  if (next_line_number_ == std::numeric_limits<std::uint64_t>::max()) {
    scan_failed_ = true;
    publish_failure(SourceError::index_budget_exceeded, 0);
    return;
  }
  ++next_line_number_;
  if (next_line_number_ % kSparseLineStride != 0)
    return;

  const std::size_t maximum_anchors = kSparseIndexBudgetBytes / sizeof(Anchor);
  if (anchors_.size() >= maximum_anchors) {
    scan_failed_ = true;
    publish_failure(SourceError::index_budget_exceeded, 0);
    return;
  }
  try {
    if (anchors_.size() == anchors_.capacity()) {
      const std::size_t next_capacity = std::min(
          maximum_anchors, std::max<std::size_t>(8, anchors_.capacity() * 2));
      anchors_.reserve(next_capacity);
    }
    anchors_.push_back({next_line_number_, byte_offset});
  } catch (...) {
    scan_failed_ = true;
    publish_failure(SourceError::index_budget_exceeded, 0);
  }
}

} // namespace plainroot::editor::prototype
