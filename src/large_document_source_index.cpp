#include "large_document_source_internal.hpp"
#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"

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
  if (info_result != PLAINROOT_CORE_STREAM_OK || !info.seekable() ||
      !info.size_known()) {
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
  original_byte_offset_ = has_utf8_bom ? 3 : 0;
  if (info.size_bytes < original_byte_offset_) {
    publish_failure(SourceError::io_error, 0);
    return false;
  }
  original_document_bytes_ = info.size_bytes - original_byte_offset_;
  scan_offset_ = 0;
  try {
    editable_ = std::make_unique<LargeDocumentPieceTable>(
        original_document_bytes_,
        [this](std::uint64_t offset, std::span<char> destination,
               std::size_t *bytes_read, std::int32_t *error) {
          return read_original(offset, destination, bytes_read, error);
        });
  } catch (...) {
    publish_failure(SourceError::out_of_memory, 0);
    return false;
  }

  try {
    anchors_.push_back({1, 0});
  } catch (...) {
    publish_failure(SourceError::index_budget_exceeded, 0);
    return false;
  }

  {
    std::lock_guard lock(mutex_);
    progress_.source_size_bytes = original_document_bytes_;
    progress_.size_known = true;
    progress_.bytes_scanned = 0;
    progress_.known_line_starts = 1;
    progress_.indexed_line_starts = 1;
    progress_.index_complete = false;
    progress_.sparse_index_bytes = anchors_.capacity() * sizeof(Anchor);
  }
  condition_.notify_all();
  return true;
}

SourceError LargeDocumentSource::read_original(
    std::uint64_t byte_offset, std::span<char> destination,
    std::size_t *bytes_read, std::int32_t *native_error) {
  if (bytes_read == nullptr || byte_offset > original_document_bytes_)
    return SourceError::out_of_range;
  *bytes_read = 0;
  if (destination.empty() || byte_offset == original_document_bytes_)
    return SourceError::none;
  if (destination.size() > original_document_bytes_ - byte_offset)
    destination = destination.first(static_cast<std::size_t>(
        original_document_bytes_ - byte_offset));
  if (byte_offset > std::numeric_limits<std::uint64_t>::max() -
                        original_byte_offset_)
    return SourceError::io_error;
  const std::uint64_t absolute_offset = original_byte_offset_ + byte_offset;
  if (!seek_absolute(absolute_offset, native_error))
    return SourceError::io_error;

  const StreamResult result =
      reader_.read(std::as_writable_bytes(destination), *bytes_read,
                   native_error);
  if (result == PLAINROOT_CORE_STREAM_END_OF_STREAM)
    return SourceError::none;
  if (result != PLAINROOT_CORE_STREAM_OK)
    return map_stream_error(result);
  return *bytes_read == 0 ? SourceError::io_error : SourceError::none;
}

void LargeDocumentSource::reset_index_after_edit() {
  if (editable_ == nullptr)
    return;
  anchors_.clear();
  anchors_.push_back({1, 0});
  scan_offset_ = 0;
  next_line_number_ = 1;
  utf8_codepoint_ = 0;
  utf8_minimum_ = 0;
  utf8_remaining_ = 0;
  pending_carriage_return_ = false;
  scan_failed_ = false;
  {
    std::lock_guard lock(mutex_);
    progress_.bytes_scanned = 0;
    progress_.source_size_bytes = editable_->size_bytes();
    progress_.size_known = true;
    progress_.known_line_starts = editable_->line_count();
    progress_.indexed_line_starts = 1;
    progress_.sparse_index_bytes = anchors_.capacity() * sizeof(Anchor);
    progress_.line_count_exact = editable_->line_count_exact();
    progress_.index_complete = false;
    progress_.failed = false;
    progress_.error = SourceError::none;
    progress_.native_error = 0;
  }
  condition_.notify_all();
}

bool LargeDocumentSource::scan_chunk() {
  std::array<char, kScanChunkBytes> buffer{};
  std::size_t bytes_read = 0;
  std::int32_t native_error = 0;
  if (editable_ == nullptr) {
    publish_failure(SourceError::io_error, 0);
    return false;
  }
  if (scan_offset_ == editable_->size_bytes()) {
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
      editable_->set_line_count(next_line_number_);
      progress_.bytes_scanned = scan_offset_;
      progress_.known_line_starts = next_line_number_;
      progress_.indexed_line_starts = next_line_number_;
      progress_.sparse_index_bytes = anchors_.capacity() * sizeof(Anchor);
      progress_.line_count_exact = true;
      progress_.index_complete = true;
      progress_.source_size_bytes = editable_->size_bytes();
      progress_.size_known = true;
    }
    condition_.notify_all();
    return true;
  }
  const SourceError read_error =
      editable_->read(scan_offset_, buffer, &bytes_read, &native_error);
  if (read_error != SourceError::none || bytes_read == 0) {
    publish_failure(read_error == SourceError::none ? SourceError::io_error
                                                    : read_error,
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
    progress_.indexed_line_starts = next_line_number_;
    if (!progress_.line_count_exact)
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
