#include "large_document_source_internal.hpp"
#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"
#include "large_document_profile.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <span>
#include <thread>
#include <utility>

namespace plainroot::editor::prototype {
using detail::accept_utf8_byte;
using detail::add_would_overflow;
using detail::kScanChunkBytes;
using detail::kSparseByteStride;
using detail::kSparseIndexBudgetBytes;
using detail::kSparseLineStride;
using detail::map_stream_error;
using StreamResult = plainroot_core_stream_result_v1;

bool LargeDocumentSource::open_source() {
  std::lock_guard state_lock(document_state_mutex_);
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

  const StreamResult version_result =
      reader_.file_version(original_file_version_, &native_error);
  if (version_result != PLAINROOT_CORE_STREAM_OK ||
      original_file_version_.size_bytes != info.size_bytes) {
    publish_failure(version_result == PLAINROOT_CORE_STREAM_OK
                        ? SourceError::source_changed
                        : map_stream_error(version_result),
                    native_error);
    return false;
  }
  if (maximum_open_bytes_ != 0 && info.size_bytes > maximum_open_bytes_) {
    publish_failure(SourceError::result_too_large, 0);
    return false;
  }
  file_version_known_ = true;
  saved_file_version_ = original_file_version_;
  saved_file_version_known_ = true;
  saved_path_ = path_;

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
  current_line_start_ = 0;
  current_line_summary_builder_.reset();
  carriage_return_offset_ = 0;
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
    progress_.document_revision = document_revision_;
    progress_.size_known = true;
    progress_.bytes_scanned = 0;
    progress_.known_line_starts = 1;
    progress_.indexed_line_starts = 1;
    progress_.index_complete = false;
    progress_.oversized_line_count = oversized_lines_.size();
    progress_.sparse_index_bytes = index_storage_bytes();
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
  if (file_version_known_) {
    plainroot::core::stream::FileVersion current_file_version;
    if (reader_.file_version(current_file_version, native_error) !=
            PLAINROOT_CORE_STREAM_OK ||
        current_file_version != original_file_version_)
      return SourceError::source_changed;
  }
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

bool LargeDocumentSource::scan_chunk() {
  std::array<char, kScanChunkBytes> buffer{};
  std::size_t bytes_read = 0;
  std::int32_t native_error = 0;
  if (editable_ == nullptr) {
    publish_failure(SourceError::io_error, 0);
    return false;
  }
  if (scan_offset_ == editable_->size_bytes()) {
    plainroot::core::stream::FileVersion current_file_version;
    if (!file_version_known_ ||
        reader_.file_version(current_file_version, nullptr) !=
            PLAINROOT_CORE_STREAM_OK ||
        current_file_version != original_file_version_) {
      publish_failure(SourceError::source_changed, 0);
      return false;
    }
    if (utf8_remaining_ != 0) {
      publish_failure(SourceError::invalid_text, 0);
      return false;
    }
    if (pending_carriage_return_) {
      pending_carriage_return_ = false;
      if (!finish_line(carriage_return_offset_, scan_offset_))
        return false;
      begin_line(scan_offset_);
      if (scan_failed_)
        return false;
    } else if (!finish_line(scan_offset_, scan_offset_)) {
      return false;
    }
    {
      std::lock_guard lock(mutex_);
      editable_->set_line_count(next_line_number_);
      progress_.bytes_scanned = scan_offset_;
      progress_.known_line_starts = next_line_number_;
      progress_.indexed_line_starts = next_line_number_;
      progress_.oversized_line_count = oversized_lines_.size();
      progress_.sparse_index_bytes = index_storage_bytes();
      progress_.line_count_exact = true;
      progress_.index_complete = true;
      progress_.source_size_bytes = editable_->size_bytes();
      progress_.size_known = true;
    }
    condition_.notify_all();
    notify_wakeup();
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
  const std::size_t oversized_count_before = oversized_lines_.size();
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
        if (!finish_line(carriage_return_offset_, offset + 1))
          return false;
        begin_line(offset + 1);
        if (scan_failed_)
          return false;
        continue;
      }
      pending_carriage_return_ = false;
      if (!finish_line(carriage_return_offset_, offset))
        return false;
      begin_line(offset);
      if (scan_failed_)
        return false;
    }

    if (value == '\r') {
      carriage_return_offset_ = offset;
      pending_carriage_return_ = true;
    } else if (value == '\n') {
      if (!finish_line(offset, offset + 1))
        return false;
      begin_line(offset + 1);
    }
    if (scan_failed_)
      return false;
    if (value != '\r' && value != '\n' && utf8_remaining_ == 0) {
      const std::uint32_t codepoint =
          value < 0x80 ? value : utf8_codepoint_;
      const std::uint8_t utf8_length =
          codepoint <= 0x7f ? 1 : codepoint <= 0x7ff ? 2
                                : codepoint <= 0xffff ? 3 : 4;
      current_line_summary_builder_.append_codepoint(codepoint, utf8_length);
    }
  }
  const bool indexed_oversized_line =
      oversized_lines_.size() > oversized_count_before;

  {
    std::lock_guard lock(mutex_);
    editable_->set_known_line_count(next_line_number_);
    progress_.bytes_scanned = scan_offset_;
    progress_.indexed_line_starts = next_line_number_;
    if (!progress_.line_count_exact)
      progress_.known_line_starts = next_line_number_;
    progress_.oversized_line_count = oversized_lines_.size();
    progress_.sparse_index_bytes = index_storage_bytes();
  }
  condition_.notify_all();
  if (indexed_oversized_line) {
    notify_wakeup();
    if (large_document_profile_pending_view_edit())
      std::this_thread::sleep_for(std::chrono::milliseconds(75));
  }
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
  current_line_start_ = byte_offset;
  current_line_summary_builder_.reset();
  const bool line_interval = next_line_number_ % kSparseLineStride == 0;
  const bool byte_interval =
      !anchors_.empty() && byte_offset >= anchors_.back().byte_offset &&
      byte_offset - anchors_.back().byte_offset >= kSparseByteStride;
  if (!line_interval && !byte_interval)
    return;

  if (!reserve_anchor_capacity()) {
    scan_failed_ = true;
    publish_failure(SourceError::index_budget_exceeded, 0);
    return;
  }
  try {
    anchors_.push_back({next_line_number_, byte_offset});
  } catch (...) {
    scan_failed_ = true;
    publish_failure(SourceError::index_budget_exceeded, 0);
  }
}

bool LargeDocumentSource::finish_line(std::uint64_t byte_end_offset,
                                      std::uint64_t next_byte_offset) {
  if (byte_end_offset < current_line_start_ ||
      next_byte_offset < byte_end_offset) {
    scan_failed_ = true;
    publish_failure(SourceError::io_error, 0);
    return false;
  }
  const std::uint64_t byte_length = byte_end_offset - current_line_start_;
  if (byte_length <= kMaximumLineBytes)
    return true;

  if (!reserve_oversized_line_capacity()) {
    scan_failed_ = true;
    publish_failure(SourceError::index_budget_exceeded, 0);
    return false;
  }
  try {
    oversized_lines_.push_back({next_line_number_, current_line_start_,
                                byte_length, next_byte_offset,
                                current_line_summary_builder_.finish(
                                    byte_length)});
  } catch (...) {
    scan_failed_ = true;
    publish_failure(SourceError::index_budget_exceeded, 0);
    return false;
  }
  {
    std::lock_guard lock(mutex_);
    progress_.oversized_line_count = oversized_lines_.size();
    progress_.sparse_index_bytes = index_storage_bytes();
  }
  condition_.notify_all();
  return true;
}

bool LargeDocumentSource::reserve_anchor_capacity() {
  if (index_storage_bytes() > kSparseIndexBudgetBytes)
    return false;
  if (anchors_.size() < anchors_.capacity())
    return true;
  const std::size_t oversized_bytes =
      oversized_lines_.capacity() * sizeof(OversizedLine);
  if (oversized_bytes >= kSparseIndexBudgetBytes)
    return false;
  const std::size_t maximum_capacity =
      (kSparseIndexBudgetBytes - oversized_bytes) / sizeof(Anchor);
  if (anchors_.size() >= maximum_capacity)
    return false;
  const std::size_t next_capacity = std::min(
      maximum_capacity, std::max<std::size_t>(8, anchors_.capacity() * 2));
  try {
    anchors_.reserve(next_capacity);
  } catch (...) {
    return false;
  }
  return index_storage_bytes() <= kSparseIndexBudgetBytes;
}

bool LargeDocumentSource::reserve_oversized_line_capacity() {
  if (index_storage_bytes() > kSparseIndexBudgetBytes)
    return false;
  if (oversized_lines_.size() < oversized_lines_.capacity())
    return true;
  const std::size_t anchor_bytes = anchors_.capacity() * sizeof(Anchor);
  if (anchor_bytes >= kSparseIndexBudgetBytes)
    return false;
  const std::size_t maximum_capacity =
      (kSparseIndexBudgetBytes - anchor_bytes) / sizeof(OversizedLine);
  if (oversized_lines_.size() >= maximum_capacity)
    return false;
  const std::size_t next_capacity = std::min(
      maximum_capacity,
      std::max<std::size_t>(8, oversized_lines_.capacity() * 2));
  try {
    oversized_lines_.reserve(next_capacity);
  } catch (...) {
    return false;
  }
  return index_storage_bytes() <= kSparseIndexBudgetBytes;
}

std::size_t LargeDocumentSource::index_storage_bytes() const {
  return anchors_.capacity() * sizeof(Anchor) +
         oversized_lines_.capacity() * sizeof(OversizedLine);
}

} // namespace plainroot::editor::prototype
