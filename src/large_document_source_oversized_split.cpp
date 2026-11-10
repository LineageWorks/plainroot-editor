#include "large_document_source_internal.hpp"
#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace plainroot::editor::prototype {
namespace {

using detail::kSparseByteStride;
using detail::kSparseIndexBudgetBytes;
using detail::kSparseLineStride;

bool shifted_offset(std::uint64_t old_offset, const EditCompletion &change,
                    std::uint64_t *new_offset) {
  if (new_offset == nullptr) return false;
  if (change.inserted_bytes >= change.removed_bytes) {
    const std::uint64_t delta =
        change.inserted_bytes - change.removed_bytes;
    if (delta > std::numeric_limits<std::uint64_t>::max() - old_offset)
      return false;
    *new_offset = old_offset + delta;
    return true;
  }
  const std::uint64_t delta = change.removed_bytes - change.inserted_bytes;
  if (old_offset < delta) return false;
  *new_offset = old_offset - delta;
  return true;
}

bool add_u64(std::uint64_t left, std::uint64_t right,
             std::uint64_t *result) {
  if (result == nullptr ||
      right > std::numeric_limits<std::uint64_t>::max() - left)
    return false;
  *result = left + right;
  return true;
}

}  // namespace

SourceError LargeDocumentSource::repair_split_oversized_line_edit(
    const OversizedLine &line, const EditCompletion &change,
    std::string_view inserted) {
  const auto fail = [this](SourceError error, std::int32_t native_error = 0) {
    publish_failure(error, native_error);
    return error;
  };
  if (editable_ == nullptr || inserted.size() != change.inserted_bytes ||
      change.change_offset < line.byte_offset ||
      line.byte_length >
          std::numeric_limits<std::uint64_t>::max() - line.byte_offset)
    return fail(SourceError::io_error);

  const SourceProgress previous = progress();
  const std::uint64_t content_end = line.byte_offset + line.byte_length;
  if (!previous.index_complete || !previous.line_count_exact ||
      change.change_offset > content_end ||
      change.removed_bytes > content_end - change.change_offset ||
      previous.source_size_bytes < change.removed_bytes ||
      previous.source_size_bytes - change.removed_bytes >
          std::numeric_limits<std::uint64_t>::max() - change.inserted_bytes)
    return fail(SourceError::io_error);

  std::uint64_t next_byte_offset = 0;
  if (!shifted_offset(line.next_byte_offset, change, &next_byte_offset))
    return fail(SourceError::io_error);
  const std::uint64_t new_size = previous.source_size_bytes -
                                 change.removed_bytes +
                                 change.inserted_bytes;
  if (new_size != editable_->size_bytes() || next_byte_offset > new_size ||
      line.next_byte_offset < content_end)
    return fail(SourceError::io_error);

  const std::uint64_t inserted_delimiter_bytes =
      line.next_byte_offset - content_end;
  std::array<char, 2> old_delimiter{};
  if (inserted_delimiter_bytes > old_delimiter.size())
    return fail(SourceError::io_error);
  if (inserted_delimiter_bytes != 0) {
    std::uint64_t shifted_content_end = 0;
    if (!shifted_offset(content_end, change, &shifted_content_end))
      return fail(SourceError::io_error);
    std::size_t bytes_read = 0;
    std::int32_t native_error = 0;
    const SourceError error = editable_->read(
        shifted_content_end,
        std::span<char>(old_delimiter.data(),
                        static_cast<std::size_t>(inserted_delimiter_bytes)),
        &bytes_read, &native_error);
    if (error != SourceError::none ||
        bytes_read != inserted_delimiter_bytes)
      return fail(error == SourceError::none ? SourceError::io_error : error,
                  native_error);
  }

  const std::uint64_t suffix_start =
      change.change_offset + change.removed_bytes;
  const std::uint64_t suffix_bytes = content_end - suffix_start;
  std::uint64_t line_number = line.line_number;
  std::uint64_t segment_start = line.byte_offset;
  std::uint64_t segment_bytes = change.change_offset - line.byte_offset;
  std::uint64_t split_count = 0;
  std::uint64_t final_segment_start = segment_start;
  bool trailing_cr_joins_old_lf = false;

  const auto append_oversized = [&](std::vector<OversizedLine> *lines,
                                    std::uint64_t start,
                                    std::uint64_t length,
                                    std::uint64_t next,
                                    std::uint64_t number) {
    if (length <= kMaximumLineBytes) return true;
    if (lines == nullptr || next < start || length > next - start)
      return false;
    try {
      lines->push_back({number, start, length, next, {}});
    } catch (...) {
      return false;
    }
    return true;
  };

  std::vector<OversizedLine> split_lines;
  std::vector<Anchor> split_anchors;
  std::uint64_t previous_anchor_offset = 0;
  const auto anchor_after_line = std::upper_bound(
      anchors_.begin(), anchors_.end(), line.line_number,
      [](std::uint64_t number, const Anchor &anchor) {
        return number < anchor.line_number;
      });
  if (anchor_after_line != anchors_.begin())
    previous_anchor_offset = std::prev(anchor_after_line)->byte_offset;

  const auto append_anchor = [&](std::uint64_t number,
                                 std::uint64_t offset) {
    if (offset < previous_anchor_offset) return false;
    const bool line_interval = number % kSparseLineStride == 0;
    const bool byte_interval =
        offset - previous_anchor_offset >= kSparseByteStride;
    if (!line_interval && !byte_interval) return true;
    try {
      split_anchors.push_back({number, offset});
    } catch (...) {
      return false;
    }
    previous_anchor_offset = offset;
    return true;
  };

  try {
    split_lines.reserve(inserted.size() / kMaximumLineBytes + 2);
    split_anchors.reserve(
        static_cast<std::size_t>(std::min<std::uint64_t>(
            inserted.size() / kSparseByteStride +
                inserted.size() / kMaximumLineBytes + 2,
            std::numeric_limits<std::size_t>::max())));
  } catch (...) {
    return fail(SourceError::out_of_memory);
  }

  for (std::size_t index = 0; index < inserted.size(); ++index) {
    const char byte = inserted[index];
    if (byte != '\r' && byte != '\n') {
      if (segment_bytes == std::numeric_limits<std::uint64_t>::max())
        return fail(SourceError::io_error);
      ++segment_bytes;
      continue;
    }

    std::uint64_t delimiter_bytes = 1;
    if (byte == '\r' && index + 1 < inserted.size() &&
        inserted[index + 1] == '\n') {
      delimiter_bytes = 2;
      ++index;
    } else if (byte == '\r' && index + 1 == inserted.size() &&
               suffix_bytes == 0 && inserted_delimiter_bytes == 1 &&
               old_delimiter[0] == '\n') {
      // The inserted CR and the existing LF form the original CRLF line
      // ending. They do not add an extra document line.
      delimiter_bytes = 1;
      trailing_cr_joins_old_lf = true;
    }

    std::uint64_t segment_end = 0;
    if (!add_u64(segment_start, segment_bytes, &segment_end))
      return fail(SourceError::io_error);
    std::uint64_t next_start = 0;
    if (trailing_cr_joins_old_lf) {
      next_start = next_byte_offset;
    } else if (!add_u64(segment_end, delimiter_bytes, &next_start)) {
      return fail(SourceError::io_error);
    }
    if (!append_oversized(&split_lines, segment_start, segment_bytes,
                          next_start, line_number))
      return fail(SourceError::out_of_memory);
    if (trailing_cr_joins_old_lf) break;

    if (line_number == std::numeric_limits<std::uint64_t>::max() ||
        split_count == std::numeric_limits<std::uint64_t>::max())
      return fail(SourceError::index_budget_exceeded);
    ++line_number;
    ++split_count;
    segment_start = next_start;
    segment_bytes = 0;
    final_segment_start = segment_start;
    if (!append_anchor(line_number, segment_start))
      return fail(SourceError::index_budget_exceeded);
  }

  if (!trailing_cr_joins_old_lf) {
    if (suffix_bytes > std::numeric_limits<std::uint64_t>::max() -
                           segment_bytes)
      return fail(SourceError::io_error);
    segment_bytes += suffix_bytes;
    if (!append_oversized(&split_lines, segment_start, segment_bytes,
                          next_byte_offset, line_number))
      return fail(SourceError::out_of_memory);
  }

  const std::uint64_t expected_line_count =
      previous.known_line_starts + split_count;
  if (expected_line_count < previous.known_line_starts ||
      change.line_count != expected_line_count ||
      editable_->line_count() != expected_line_count ||
      !editable_->line_count_exact())
    return fail(SourceError::io_error);

  const auto target = std::lower_bound(
      oversized_lines_.begin(), oversized_lines_.end(), line.line_number,
      [](const OversizedLine &item, std::uint64_t number) {
        return item.line_number < number;
      });
  if (target == oversized_lines_.end() ||
      target->line_number != line.line_number ||
      target->byte_offset != line.byte_offset ||
      target->byte_length != line.byte_length ||
      target->next_byte_offset != line.next_byte_offset)
    return fail(SourceError::io_error);
  const std::size_t target_index =
      static_cast<std::size_t>(target - oversized_lines_.begin());

  std::vector<OversizedLine> next_oversized;
  std::vector<Anchor> next_anchors;
  const std::size_t following_oversized =
      oversized_lines_.size() - target_index - 1;
  const std::size_t following_anchors = static_cast<std::size_t>(
      anchors_.end() - anchor_after_line);
  const std::size_t preceding_anchors = static_cast<std::size_t>(
      anchor_after_line - anchors_.begin());
  if (split_lines.size() > std::numeric_limits<std::size_t>::max() -
                               target_index - following_oversized ||
      split_anchors.size() > std::numeric_limits<std::size_t>::max() -
                                 preceding_anchors - following_anchors)
    return fail(SourceError::index_budget_exceeded);
  try {
    next_oversized.reserve(target_index + split_lines.size() +
                           following_oversized);
    next_anchors.reserve(preceding_anchors + split_anchors.size() +
                         following_anchors + 1);
    next_oversized.insert(next_oversized.end(), oversized_lines_.begin(),
                          target);
    next_oversized.insert(next_oversized.end(), split_lines.begin(),
                          split_lines.end());
    for (auto iterator = target + 1; iterator != oversized_lines_.end();
         ++iterator) {
      if (iterator->line_number <= line.line_number ||
          iterator->byte_offset < line.next_byte_offset ||
          iterator->next_byte_offset < line.next_byte_offset ||
          iterator->line_number >
              std::numeric_limits<std::uint64_t>::max() - split_count)
        return fail(SourceError::io_error);
      OversizedLine shifted = *iterator;
      if (!shifted_offset(iterator->byte_offset, change,
                          &shifted.byte_offset) ||
          !shifted_offset(iterator->next_byte_offset, change,
                          &shifted.next_byte_offset))
        return fail(SourceError::io_error);
      shifted.line_number += split_count;
      next_oversized.push_back(shifted);
    }

    next_anchors.insert(next_anchors.end(), anchors_.begin(), anchor_after_line);
    next_anchors.insert(next_anchors.end(), split_anchors.begin(),
                        split_anchors.end());

    if (line.line_number == std::numeric_limits<std::uint64_t>::max())
      return fail(SourceError::index_budget_exceeded);
    const std::uint64_t old_next_line = line.line_number + 1;
    const bool old_next_is_anchored = std::any_of(
        anchor_after_line, anchors_.end(), [old_next_line](const Anchor &item) {
          return item.line_number == old_next_line;
        });
    if (inserted_delimiter_bytes != 0 && !old_next_is_anchored) {
      std::uint64_t shifted_old_next = 0;
      if (!shifted_offset(line.next_byte_offset, change, &shifted_old_next) ||
          old_next_line > std::numeric_limits<std::uint64_t>::max() - split_count)
        return fail(SourceError::io_error);
      const std::uint64_t shifted_line = old_next_line + split_count;
      const std::uint64_t last_anchor =
          next_anchors.empty() ? 0 : next_anchors.back().byte_offset;
      if (shifted_old_next < last_anchor)
        return fail(SourceError::io_error);
      if (shifted_line % kSparseLineStride == 0 ||
          shifted_old_next - last_anchor >= kSparseByteStride)
        next_anchors.push_back({shifted_line, shifted_old_next});
    }
    for (auto iterator = anchor_after_line; iterator != anchors_.end();
         ++iterator) {
      if (iterator->line_number <= line.line_number ||
          iterator->byte_offset < line.next_byte_offset ||
          iterator->line_number >
              std::numeric_limits<std::uint64_t>::max() - split_count)
        return fail(SourceError::io_error);
      Anchor shifted = *iterator;
      if (!shifted_offset(iterator->byte_offset, change,
                          &shifted.byte_offset))
        return fail(SourceError::io_error);
      shifted.line_number += split_count;
      next_anchors.push_back(shifted);
    }
  } catch (...) {
    return fail(SourceError::out_of_memory);
  }

  if (next_oversized.capacity() >
          kSparseIndexBudgetBytes / sizeof(OversizedLine) ||
      next_anchors.capacity() >
          (kSparseIndexBudgetBytes -
           next_oversized.capacity() * sizeof(OversizedLine)) /
              sizeof(Anchor))
    return fail(SourceError::index_budget_exceeded);

  std::uint64_t next_current_line_start = current_line_start_;
  if (line.next_byte_offset == previous.source_size_bytes &&
      inserted_delimiter_bytes == 0)
    next_current_line_start = final_segment_start;
  else if (current_line_start_ >= line.next_byte_offset &&
           !shifted_offset(current_line_start_, change,
                           &next_current_line_start))
    return fail(SourceError::io_error);
  oversized_lines_.swap(next_oversized);
  anchors_.swap(next_anchors);
  current_line_start_ = next_current_line_start;
  scan_offset_ = new_size;
  next_line_number_ = expected_line_count;
  pending_carriage_return_ = false;
  utf8_codepoint_ = 0;
  utf8_minimum_ = 0;
  utf8_remaining_ = 0;
  {
    std::lock_guard lock(mutex_);
    progress_.document_revision = document_revision_;
    progress_.bytes_scanned = new_size;
    progress_.last_edit_reindex_bytes = 0;
    progress_.source_size_bytes = new_size;
    progress_.known_line_starts = expected_line_count;
    progress_.indexed_line_starts = expected_line_count;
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

}  // namespace plainroot::editor::prototype
