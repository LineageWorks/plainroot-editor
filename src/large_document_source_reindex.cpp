#include "large_document_source_internal.hpp"
#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <span>
#include <vector>

namespace plainroot::editor::prototype {
using detail::accept_utf8_byte;
using detail::kScanChunkBytes;
using detail::kSparseByteStride;
using detail::kSparseIndexBudgetBytes;
using detail::kSparseLineStride;

bool LargeDocumentSource::edit_touches_oversized_line(
    std::uint64_t offset, std::uint64_t remove_bytes) const {
  if (editable_ == nullptr || offset > editable_->size_bytes() ||
      remove_bytes > editable_->size_bytes() - offset)
    return true;
  const std::uint64_t end = offset + remove_bytes;
  for (const OversizedLine &line : oversized_lines_) {
    if (remove_bytes == 0) {
      if (offset >= line.byte_offset && offset < line.next_byte_offset)
        return true;
      continue;
    }
    const bool intersects = offset < line.next_byte_offset &&
                            end > line.byte_offset;
    if (intersects &&
        !(offset <= line.byte_offset && end >= line.next_byte_offset))
      return true;
  }
  return false;
}

SourceError LargeDocumentSource::repair_index_after_edit(
    const EditCompletion &change) {
  const auto fail = [this](SourceError error, std::int32_t native_error = 0) {
    publish_failure(error, native_error);
    return error;
  };
  if (editable_ == nullptr || anchors_.empty())
    return fail(SourceError::io_error);

  SourceProgress previous;
  {
    std::lock_guard lock(mutex_);
    previous = progress_;
  }
  if (!previous.index_complete || !previous.line_count_exact ||
      !editable_->line_count_exact())
    return restart_partial_index_after_edit(change, previous);
  if (previous.known_line_starts == 0 ||
      change.change_offset > previous.source_size_bytes ||
      change.removed_bytes >
          previous.source_size_bytes - change.change_offset ||
      change.inserted_bytes >
          std::numeric_limits<std::uint64_t>::max() -
              (previous.source_size_bytes - change.removed_bytes))
    return fail(SourceError::io_error);

  const std::uint64_t old_end = change.change_offset + change.removed_bytes;
  const std::uint64_t new_size = editable_->size_bytes();
  const std::uint64_t new_end = change.change_offset + change.inserted_bytes;
  if (new_size != previous.source_size_bytes - change.removed_bytes +
                      change.inserted_bytes ||
      new_end > new_size)
    return fail(SourceError::io_error);

  const auto start_after = std::upper_bound(
      anchors_.begin(), anchors_.end(), change.change_offset,
      [](std::uint64_t offset, const Anchor &anchor) {
        return offset < anchor.byte_offset;
      });
  if (start_after == anchors_.begin())
    return fail(SourceError::io_error);
  const auto start = start_after - 1;
  const std::size_t start_index =
      static_cast<std::size_t>(start - anchors_.begin());
  const std::uint64_t start_line_number = start->line_number;
  const std::uint64_t start_byte_offset = start->byte_offset;

  const auto join = std::upper_bound(
      anchors_.begin(), anchors_.end(), old_end,
      [](std::uint64_t offset, const Anchor &anchor) {
        return offset < anchor.byte_offset;
      });
  const bool has_join = join != anchors_.end();
  const std::size_t join_index =
      has_join ? static_cast<std::size_t>(join - anchors_.begin())
               : anchors_.size();
  const std::uint64_t old_join_byte =
      has_join ? join->byte_offset : previous.source_size_bytes;
  const std::uint64_t old_join_line =
      has_join ? join->line_number : previous.known_line_starts;
  if (old_join_byte < old_end || old_join_line == 0 ||
      previous.known_line_starts < old_join_line)
    return fail(SourceError::io_error);

  const std::uint64_t unchanged_suffix_bytes =
      previous.source_size_bytes - old_join_byte;
  const std::uint64_t unchanged_suffix_lines =
      previous.known_line_starts - old_join_line;
  if (unchanged_suffix_bytes > new_size ||
      unchanged_suffix_lines >= editable_->line_count())
    return fail(SourceError::io_error);
  const std::uint64_t new_join_byte = new_size - unchanged_suffix_bytes;
  const std::uint64_t new_join_line =
      editable_->line_count() - unchanged_suffix_lines;

  std::vector<Anchor> rebuilt_anchors;
  std::vector<OversizedLine> rebuilt_oversized;
  std::uint64_t scan_offset = start_byte_offset;
  std::uint64_t line_start = scan_offset;
  std::uint64_t line_number = start_line_number;
  std::uint64_t line_bytes = 0;
  std::uint64_t previous_anchor_offset = start_byte_offset;
  std::uint64_t carriage_return_offset = 0;
  std::uint32_t codepoint = 0;
  std::uint32_t minimum = 0;
  std::uint8_t remaining = 0;
  std::size_t bytes_scanned = 0;
  bool pending_carriage_return = false;

  const auto finish_line = [&](std::uint64_t byte_end,
                               std::uint64_t next_byte) -> bool {
    if (byte_end < line_start || next_byte < byte_end)
      return false;
    const std::uint64_t length = byte_end - line_start;
    if (length > kMaximumLineBytes) {
      try {
        rebuilt_oversized.push_back(
            {line_number, line_start, length, next_byte});
      } catch (...) {
        return false;
      }
    }
    return true;
  };

  const auto begin_line = [&](std::uint64_t byte_offset) -> bool {
    if (line_number == std::numeric_limits<std::uint64_t>::max())
      return false;
    ++line_number;
    line_start = byte_offset;
    line_bytes = 0;
    const bool line_interval = line_number % kSparseLineStride == 0;
    const bool byte_interval =
        byte_offset >= previous_anchor_offset &&
        byte_offset - previous_anchor_offset >= kSparseByteStride;
    if (!line_interval && !byte_interval)
      return true;
    try {
      rebuilt_anchors.push_back({line_number, byte_offset});
    } catch (...) {
      return false;
    }
    previous_anchor_offset = byte_offset;
    return true;
  };

  std::array<char, kScanChunkBytes> buffer{};
  while (scan_offset < new_join_byte) {
    const std::uint64_t remaining_bytes = new_join_byte - scan_offset;
    const std::size_t request_bytes = static_cast<std::size_t>(
        std::min<std::uint64_t>(remaining_bytes, buffer.size()));
    std::size_t bytes_read = 0;
    std::int32_t native_error = 0;
    const SourceError read_error = editable_->read(
        scan_offset, std::span<char>(buffer.data(), request_bytes),
        &bytes_read, &native_error);
    if (read_error != SourceError::none || bytes_read == 0)
      return fail(read_error == SourceError::none ? SourceError::io_error
                                                   : read_error,
                  native_error);

    const std::uint64_t chunk_offset = scan_offset;
    scan_offset += bytes_read;
    if (bytes_read > std::numeric_limits<std::size_t>::max() - bytes_scanned)
      return fail(SourceError::io_error);
    bytes_scanned += bytes_read;

    for (std::size_t index = 0; index < bytes_read; ++index) {
      const auto value = static_cast<unsigned char>(buffer[index]);
      const std::uint64_t offset = chunk_offset + index;
      if (value == 0 || !accept_utf8_byte(value, &codepoint, &minimum,
                                          &remaining))
        return fail(SourceError::invalid_text);

      if (pending_carriage_return) {
        if (value == '\n') {
          if (!finish_line(carriage_return_offset, offset + 1) ||
              !begin_line(offset + 1))
            return fail(SourceError::index_budget_exceeded);
          pending_carriage_return = false;
          continue;
        }
        if (!finish_line(carriage_return_offset, offset) ||
            !begin_line(offset))
          return fail(SourceError::index_budget_exceeded);
        pending_carriage_return = false;
      }

      if (value == '\r') {
        carriage_return_offset = offset;
        pending_carriage_return = true;
      } else if (value == '\n') {
        if (!finish_line(offset, offset + 1) || !begin_line(offset + 1))
          return fail(SourceError::index_budget_exceeded);
      } else {
        if (line_bytes == std::numeric_limits<std::uint64_t>::max())
          return fail(SourceError::io_error);
        ++line_bytes;
      }
    }
  }

  if (remaining != 0)
    return fail(SourceError::invalid_text);
  if (has_join) {
    if (pending_carriage_return || line_start != new_join_byte ||
        line_bytes != 0 || line_number != new_join_line)
      return fail(SourceError::io_error);
  } else {
    if (pending_carriage_return) {
      if (!finish_line(carriage_return_offset, new_join_byte) ||
          !begin_line(new_join_byte))
        return fail(SourceError::index_budget_exceeded);
    } else if (!finish_line(new_join_byte, new_join_byte)) {
      return fail(SourceError::index_budget_exceeded);
    }
    if (line_number != editable_->line_count())
      return fail(SourceError::io_error);
  }

  const std::size_t anchors_removed =
      has_join ? join_index - start_index : anchors_.size() - start_index - 1;
  const std::size_t oversized_first = static_cast<std::size_t>(
      std::lower_bound(oversized_lines_.begin(), oversized_lines_.end(),
                       start->line_number,
                       [](const OversizedLine &line, std::uint64_t number) {
                         return line.line_number < number;
                       }) -
      oversized_lines_.begin());
  const std::size_t oversized_join = has_join
      ? static_cast<std::size_t>(
            std::lower_bound(oversized_lines_.begin(), oversized_lines_.end(),
                             join->line_number,
                             [](const OversizedLine &line,
                                std::uint64_t number) {
                               return line.line_number < number;
                             }) -
            oversized_lines_.begin())
      : oversized_lines_.size();
  const std::size_t oversized_removed = oversized_join - oversized_first;

  if (rebuilt_anchors.size() >
          std::numeric_limits<std::size_t>::max() -
              (anchors_.size() - anchors_removed) ||
      rebuilt_oversized.size() >
          std::numeric_limits<std::size_t>::max() -
              (oversized_lines_.size() - oversized_removed))
    return fail(SourceError::index_budget_exceeded);
  const std::size_t next_anchor_count =
      anchors_.size() - anchors_removed + rebuilt_anchors.size();
  const std::size_t next_oversized_count =
      oversized_lines_.size() - oversized_removed + rebuilt_oversized.size();
  const std::size_t next_anchor_capacity =
      std::max(anchors_.capacity(), next_anchor_count);
  const std::size_t next_oversized_capacity =
      std::max(oversized_lines_.capacity(), next_oversized_count);
  if (next_oversized_capacity >
          kSparseIndexBudgetBytes / sizeof(OversizedLine) ||
      next_anchor_capacity >
          (kSparseIndexBudgetBytes -
           next_oversized_capacity * sizeof(OversizedLine)) /
              sizeof(Anchor))
    return fail(SourceError::index_budget_exceeded);
  try {
    anchors_.reserve(next_anchor_count);
    oversized_lines_.reserve(next_oversized_count);
  } catch (...) {
    return fail(SourceError::out_of_memory);
  }
  if (index_storage_bytes() > kSparseIndexBudgetBytes)
    return fail(SourceError::index_budget_exceeded);

  if (has_join) {
    for (std::size_t index = join_index + 1; index < anchors_.size(); ++index) {
      Anchor &anchor = anchors_[index];
      if (anchor.byte_offset < old_join_byte ||
          anchor.line_number < old_join_line ||
          anchor.byte_offset - old_join_byte >
              std::numeric_limits<std::uint64_t>::max() - new_join_byte ||
          anchor.line_number - old_join_line >
              std::numeric_limits<std::uint64_t>::max() - new_join_line)
        return fail(SourceError::io_error);
      anchor.byte_offset =
          new_join_byte + (anchor.byte_offset - old_join_byte);
      anchor.line_number =
          new_join_line + (anchor.line_number - old_join_line);
    }
    for (std::size_t index = oversized_join; index < oversized_lines_.size();
         ++index) {
      OversizedLine &line = oversized_lines_[index];
      if (line.byte_offset < old_join_byte ||
          line.next_byte_offset < old_join_byte ||
          line.line_number < old_join_line ||
          line.next_byte_offset - old_join_byte >
              std::numeric_limits<std::uint64_t>::max() - new_join_byte ||
          line.line_number - old_join_line >
              std::numeric_limits<std::uint64_t>::max() - new_join_line)
        return fail(SourceError::io_error);
      line.byte_offset = new_join_byte + (line.byte_offset - old_join_byte);
      line.next_byte_offset =
          new_join_byte + (line.next_byte_offset - old_join_byte);
      line.line_number =
          new_join_line + (line.line_number - old_join_line);
    }
  }

  const auto anchor_erase_begin = anchors_.begin() +
      static_cast<std::ptrdiff_t>(start_index + 1);
  const auto anchor_erase_end = anchors_.begin() +
      static_cast<std::ptrdiff_t>(has_join ? join_index + 1 : anchors_.size());
  anchors_.erase(anchor_erase_begin, anchor_erase_end);
  anchors_.insert(anchors_.begin() +
                      static_cast<std::ptrdiff_t>(start_index + 1),
                  rebuilt_anchors.begin(), rebuilt_anchors.end());

  const auto oversized_erase_begin = oversized_lines_.begin() +
      static_cast<std::ptrdiff_t>(oversized_first);
  const auto oversized_erase_end = oversized_lines_.begin() +
      static_cast<std::ptrdiff_t>(oversized_join);
  oversized_lines_.erase(oversized_erase_begin, oversized_erase_end);
  const auto oversized_insert = std::lower_bound(
      oversized_lines_.begin(), oversized_lines_.end(), start_line_number,
      [](const OversizedLine &line, std::uint64_t number) {
        return line.line_number < number;
      });
  oversized_lines_.insert(oversized_insert, rebuilt_oversized.begin(),
                          rebuilt_oversized.end());

  {
    std::lock_guard lock(mutex_);
    progress_.bytes_scanned = new_size;
    progress_.last_edit_reindex_bytes = bytes_scanned;
    progress_.source_size_bytes = new_size;
    progress_.known_line_starts = editable_->line_count();
    progress_.indexed_line_starts = editable_->line_count();
    progress_.oversized_line_count = oversized_lines_.size();
    progress_.sparse_index_bytes = index_storage_bytes();
    progress_.line_count_exact = true;
    progress_.index_complete = true;
    progress_.failed = false;
    progress_.error = SourceError::none;
    progress_.native_error = 0;
  }
  condition_.notify_all();
  return SourceError::none;
}

} // namespace plainroot::editor::prototype
