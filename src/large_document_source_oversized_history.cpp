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

bool unshifted_offset(std::uint64_t new_offset, const EditCompletion &change,
                      std::uint64_t *old_offset) {
  if (old_offset == nullptr) return false;
  if (change.inserted_bytes >= change.removed_bytes) {
    const std::uint64_t delta =
        change.inserted_bytes - change.removed_bytes;
    if (new_offset < delta) return false;
    *old_offset = new_offset - delta;
    return true;
  }
  const std::uint64_t delta = change.removed_bytes - change.inserted_bytes;
  if (delta > std::numeric_limits<std::uint64_t>::max() - new_offset)
    return false;
  *old_offset = new_offset + delta;
  return true;
}

SourceError read_short_line_extent(LargeDocumentPieceTable *table,
                                   std::uint64_t line_start,
                                   std::uint64_t document_size,
                                   std::uint64_t *line_length,
                                   std::uint64_t *next_byte_offset,
                                   std::int32_t *native_error) {
  if (table == nullptr || line_length == nullptr ||
      next_byte_offset == nullptr || line_start > document_size)
    return SourceError::io_error;

  std::array<char, 4096> buffer{};
  const std::uint64_t maximum_scan = std::min<std::uint64_t>(
      document_size - line_start, LargeDocumentSource::kMaximumLineBytes + 2);
  std::uint64_t scanned = 0;
  while (scanned < maximum_scan) {
    const std::size_t request_bytes = static_cast<std::size_t>(
        std::min<std::uint64_t>(maximum_scan - scanned, buffer.size()));
    std::size_t bytes_read = 0;
    const SourceError error = table->read(
        line_start + scanned,
        std::span<char>(buffer.data(), request_bytes), &bytes_read,
        native_error);
    if (error != SourceError::none) return error;
    if (bytes_read == 0 || bytes_read > request_bytes)
      return SourceError::io_error;

    for (std::size_t index = 0; index < bytes_read; ++index) {
      const char byte = buffer[index];
      if (byte != '\r' && byte != '\n') continue;
      const std::uint64_t delimiter_offset = line_start + scanned + index;
      const std::uint64_t length = delimiter_offset - line_start;
      if (length > LargeDocumentSource::kMaximumLineBytes)
        return SourceError::io_error;
      std::uint64_t delimiter_bytes = 1;
      if (byte == '\r' && delimiter_offset + 1 < document_size) {
        char next_byte = 0;
        std::size_t next_read = 0;
        const SourceError lookahead_error = table->read(
            delimiter_offset + 1, std::span<char>(&next_byte, 1), &next_read,
            native_error);
        if (lookahead_error != SourceError::none) return lookahead_error;
        if (next_read != 1) return SourceError::io_error;
        if (next_byte == '\n') delimiter_bytes = 2;
      }
      *line_length = length;
      *next_byte_offset = delimiter_offset + delimiter_bytes;
      return SourceError::none;
    }
    scanned += bytes_read;
  }

  const std::uint64_t remaining = document_size - line_start;
  if (remaining > LargeDocumentSource::kMaximumLineBytes)
    return SourceError::io_error;
  *line_length = remaining;
  *next_byte_offset = document_size;
  return SourceError::none;
}

}  // namespace

SourceError LargeDocumentSource::repair_merged_oversized_line_edit(
    const OversizedLine &line, const EditCompletion &change) {
  const auto fail = [this](SourceError error, std::int32_t native_error = 0) {
    publish_failure(error, native_error);
    return error;
  };
  if (editable_ == nullptr || line.byte_length >
                                  std::numeric_limits<std::uint64_t>::max() -
                                      line.byte_offset)
    return fail(SourceError::io_error);
  const SourceProgress previous = progress();
  const auto first = std::lower_bound(
      oversized_lines_.begin(), oversized_lines_.end(), line.line_number,
      [](const OversizedLine &item, std::uint64_t number) {
        return item.line_number < number;
      });
  if (first == oversized_lines_.end() ||
      first->line_number != line.line_number ||
      first->byte_offset != line.byte_offset ||
      first->byte_length != line.byte_length ||
      first->next_byte_offset != line.next_byte_offset ||
      first->line_number == std::numeric_limits<std::uint64_t>::max())
    return fail(SourceError::io_error);
  const std::uint64_t first_offset = first->byte_offset;
  const std::uint64_t first_length = first->byte_length;
  const std::uint64_t first_next = first->next_byte_offset;
  const std::uint64_t second_line_number = first->line_number + 1;
  const std::uint64_t second_offset = first_next;
  if (change.inserted_bytes >
      std::numeric_limits<std::uint64_t>::max() - change.change_offset)
    return fail(SourceError::io_error);
  const std::uint64_t post_second_offset =
      change.change_offset + change.inserted_bytes;
  const std::uint64_t current_size = editable_->size_bytes();
  std::uint64_t second_length = 0;
  std::uint64_t post_second_next = 0;
  std::uint64_t pre_second_next = 0;
  const std::uint64_t first_end = first_offset + first_length;
  if (first_next < first_end || change.change_offset != first_end ||
      change.removed_bytes != second_offset - first_end ||
      second_offset > previous.source_size_bytes ||
      previous.source_size_bytes < change.removed_bytes ||
      previous.source_size_bytes - change.removed_bytes >
          std::numeric_limits<std::uint64_t>::max() - change.inserted_bytes ||
      current_size != previous.source_size_bytes - change.removed_bytes +
                          change.inserted_bytes ||
      previous.known_line_starts == 0 ||
      change.line_count != previous.known_line_starts - 1 ||
      editable_->line_count() != change.line_count ||
      !editable_->line_count_exact())
    return fail(SourceError::io_error);

  const auto second_record = std::lower_bound(
      oversized_lines_.begin(), oversized_lines_.end(), second_line_number,
      [](const OversizedLine &item, std::uint64_t number) {
        return item.line_number < number;
      });
  if (second_record != oversized_lines_.end() &&
      second_record->line_number == second_line_number) {
    if (second_record->byte_offset != second_offset ||
        second_record->byte_length >
            std::numeric_limits<std::uint64_t>::max() - post_second_offset ||
        !shifted_offset(second_record->next_byte_offset, change,
                        &post_second_next))
      return fail(SourceError::io_error);
    second_length = second_record->byte_length;
  } else {
    std::int32_t native_error = 0;
    const SourceError extent_error = read_short_line_extent(
        editable_.get(), post_second_offset, current_size,
        &second_length, &post_second_next, &native_error);
    if (extent_error != SourceError::none)
      return fail(extent_error);
  }
  if (second_length >
          std::numeric_limits<std::uint64_t>::max() - post_second_offset ||
      post_second_next < post_second_offset + second_length ||
      post_second_next > current_size ||
      !unshifted_offset(post_second_next, change, &pre_second_next) ||
      pre_second_next > previous.source_size_bytes ||
      change.inserted_bytes > std::numeric_limits<std::uint64_t>::max() -
                                  first_length ||
      second_length > std::numeric_limits<std::uint64_t>::max() -
                          first_length - change.inserted_bytes)
    return fail(SourceError::io_error);

  const std::uint64_t merged_length = first_length + change.inserted_bytes +
                                      second_length;
  const std::uint64_t merged_next = post_second_next;

  std::vector<OversizedLine> next_oversized;
  std::vector<Anchor> next_anchors;
  const std::size_t first_index =
      static_cast<std::size_t>(first - oversized_lines_.begin());
  const auto following_start = std::upper_bound(
      oversized_lines_.begin(), oversized_lines_.end(), second_line_number,
      [](std::uint64_t number, const OversizedLine &item) {
        return number < item.line_number;
      });
  const std::size_t following_oversized =
      static_cast<std::size_t>(oversized_lines_.end() - following_start);
  const auto second_anchor = std::upper_bound(
      anchors_.begin(), anchors_.end(), second_line_number,
      [](std::uint64_t number, const Anchor &anchor) {
        return number < anchor.line_number;
      });
  const std::size_t following_anchors =
      static_cast<std::size_t>(anchors_.end() - second_anchor);
  try {
    next_oversized.reserve(first_index + following_oversized + 1);
    next_anchors.reserve(static_cast<std::size_t>(second_anchor - anchors_.begin()) +
                         following_anchors);
    next_oversized.insert(next_oversized.end(), oversized_lines_.begin(), first);
    if (merged_length > kMaximumLineBytes)
      next_oversized.push_back({line.line_number, first_offset, merged_length,
                                merged_next, {}});
    for (auto iterator = following_start;
         iterator != oversized_lines_.end(); ++iterator) {
      if (iterator->line_number <= second_line_number ||
          iterator->byte_offset < pre_second_next ||
          iterator->next_byte_offset < pre_second_next ||
          iterator->line_number == 0)
        return fail(SourceError::io_error);
      OversizedLine shifted = *iterator;
      if (!shifted_offset(iterator->byte_offset, change,
                          &shifted.byte_offset) ||
          !shifted_offset(iterator->next_byte_offset, change,
                          &shifted.next_byte_offset))
        return fail(SourceError::io_error);
      --shifted.line_number;
      next_oversized.push_back(shifted);
    }
    for (auto iterator = anchors_.begin(); iterator != second_anchor;
         ++iterator) {
      if (iterator->line_number == second_line_number) continue;
      next_anchors.push_back(*iterator);
    }
    for (auto iterator = second_anchor; iterator != anchors_.end(); ++iterator) {
      if (iterator->line_number <= second_line_number ||
          iterator->byte_offset < pre_second_next)
        return fail(SourceError::io_error);
      Anchor shifted = *iterator;
      if (!shifted_offset(iterator->byte_offset, change,
                          &shifted.byte_offset))
        return fail(SourceError::io_error);
      --shifted.line_number;
      next_anchors.push_back(shifted);
    }
  } catch (...) {
    return fail(SourceError::out_of_memory);
  }
  if (next_oversized.capacity() >
          detail::kSparseIndexBudgetBytes / sizeof(OversizedLine) ||
      next_anchors.capacity() >
          (detail::kSparseIndexBudgetBytes -
           next_oversized.capacity() * sizeof(OversizedLine)) /
              sizeof(Anchor))
    return fail(SourceError::index_budget_exceeded);

  std::uint64_t next_current_line_start = current_line_start_;
  if (pre_second_next == previous.source_size_bytes &&
      pre_second_next == second_offset + second_length)
    next_current_line_start = first_offset;
  else if (current_line_start_ >= pre_second_next &&
           !shifted_offset(current_line_start_, change,
                           &next_current_line_start))
    return fail(SourceError::io_error);
  oversized_lines_.swap(next_oversized);
  anchors_.swap(next_anchors);
  current_line_start_ = next_current_line_start;
  scan_offset_ = editable_->size_bytes();
  next_line_number_ = change.line_count;
  pending_carriage_return_ = false;
  utf8_codepoint_ = 0;
  utf8_minimum_ = 0;
  utf8_remaining_ = 0;
  {
    std::lock_guard lock(mutex_);
    progress_.document_revision = document_revision_;
    progress_.bytes_scanned = current_size;
    progress_.last_edit_reindex_bytes = 0;
    progress_.source_size_bytes = current_size;
    progress_.known_line_starts = change.line_count;
    progress_.indexed_line_starts = change.line_count;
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

SourceError LargeDocumentSource::repair_oversized_line_history_edit(
    const EditCompletion &change, const SourceProgress &previous) {
  if (change.inserted_bytes <= LargeDocumentPieceTable::kMaximumEditBytes &&
      partial_current_line_edit_range_supported(
          change.change_offset, change.removed_bytes, previous)) {
    std::string inserted;
    try {
      inserted.resize(static_cast<std::size_t>(change.inserted_bytes));
    } catch (...) {
      return repair_index_after_edit(change);
    }
    if (!inserted.empty()) {
      std::size_t bytes_read = 0;
      std::int32_t native_error = 0;
      const SourceError read_error = editable_->read(
          change.change_offset, std::span<char>(inserted.data(), inserted.size()),
          &bytes_read, &native_error);
      if (read_error != SourceError::none || bytes_read != inserted.size())
        return repair_index_after_edit(change);
    }
    if (inserted.find_first_of("\r\n") == std::string::npos) {
      const SourceError error =
          repair_partial_current_line_edit(change, inserted, previous);
      if (error == SourceError::none)
        return error;
      return repair_index_after_edit(change);
    }
  }

  OversizedLine line;
  const auto plan = plan_oversized_line_history_edit(change, previous, &line);
  if (plan == OversizedEditPlan::merge_content)
    return repair_merged_oversized_line_edit(line, change);
  if (plan == OversizedEditPlan::flat_content)
    return repair_flat_oversized_line_edit(line, change);

  if (!previous.index_complete &&
      change.inserted_bytes <= LargeDocumentPieceTable::kMaximumEditBytes) {
    std::string inserted;
    try {
      inserted.resize(static_cast<std::size_t>(change.inserted_bytes));
    } catch (...) {
      return repair_index_after_edit(change);
    }
    if (!inserted.empty()) {
      std::size_t bytes_read = 0;
      std::int32_t native_error = 0;
      const SourceError read_error = editable_->read(
          change.change_offset,
          std::span<char>(inserted.data(), inserted.size()), &bytes_read,
          &native_error);
      if (read_error != SourceError::none || bytes_read != inserted.size())
        return repair_index_after_edit(change);
    }
    const auto edit_plan = plan_oversized_line_edit(
        change.change_offset, change.removed_bytes, inserted, &line);
    if (edit_plan == OversizedEditPlan::indexed_flat_content)
      return repair_indexed_flat_oversized_line_edit(
          line, change, inserted, previous);
  }

  if (change.line_count > previous.known_line_starts &&
      change.inserted_bytes <= LargeDocumentPieceTable::kMaximumEditBytes) {
    std::string inserted;
    try {
      inserted.resize(static_cast<std::size_t>(change.inserted_bytes));
    } catch (...) {
      return SourceError::out_of_memory;
    }
    if (!inserted.empty()) {
      std::size_t bytes_read = 0;
      std::int32_t native_error = 0;
      const SourceError error = editable_->read(
          change.change_offset, std::span<char>(inserted.data(), inserted.size()),
          &bytes_read, &native_error);
      if (error != SourceError::none || bytes_read != inserted.size())
        return error == SourceError::none ? SourceError::io_error : error;
    }
    const auto edit_plan = plan_oversized_line_edit(
        change.change_offset, change.removed_bytes, inserted, &line);
    if (edit_plan == OversizedEditPlan::split_content)
      return repair_split_oversized_line_edit(line, change, inserted);
    if (edit_plan == OversizedEditPlan::flat_content)
      return repair_flat_oversized_line_edit(line, change);
  }
  return repair_index_after_edit(change);
}

}  // namespace plainroot::editor::prototype
