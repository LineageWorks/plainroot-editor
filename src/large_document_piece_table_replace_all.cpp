#include "large_document_piece_table_prototype.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace plainroot::editor::prototype {

EditCompletion LargeDocumentPieceTable::replace_all(
    std::span<const std::uint64_t> match_offsets, std::uint64_t match_bytes,
    std::string_view replacement, std::uint64_t expected_revision) {
  if (expected_revision != revision_)
    return completion(EditResult::stale_revision);
  if (revision_ == std::numeric_limits<std::uint64_t>::max())
    return completion(EditResult::limit_exceeded);
  if (match_offsets.empty()) {
    EditCompletion unchanged = completion(EditResult::applied);
    unchanged.no_op = true;
    return unchanged;
  }
  if (match_bytes == 0 || !valid_utf8(replacement) ||
      replacement.find('\n') != std::string_view::npos ||
      replacement.find('\r') != std::string_view::npos)
    return completion(EditResult::invalid_text);
  if (match_offsets.size() > kMaximumReplaceAllMatches)
    return completion(EditResult::limit_exceeded);

  const std::uint64_t count = match_offsets.size();
  if (match_bytes > std::numeric_limits<std::uint64_t>::max() / count ||
      replacement.size() > std::numeric_limits<std::uint64_t>::max() / count)
    return completion(EditResult::limit_exceeded);
  const std::uint64_t removed_bytes = match_bytes * count;
  const std::uint64_t inserted_bytes = replacement.size() * count;
  if (removed_bytes > size_bytes_ ||
      inserted_bytes > std::numeric_limits<std::uint64_t>::max() -
                           (size_bytes_ - removed_bytes))
    return completion(EditResult::limit_exceeded);

  std::uint64_t previous_end = 0;
  bool first = true;
  for (const std::uint64_t offset : match_offsets) {
    if (offset > size_bytes_ || match_bytes > size_bytes_ - offset ||
        (!first && offset < previous_end))
      return completion(EditResult::invalid_range);
    previous_end = offset + match_bytes;
    first = false;
  }
  if (replacement.size() > kMaximumAddedBytes - added_.size())
    return completion(EditResult::limit_exceeded);

  std::vector<Piece> next_pieces;
  std::vector<Piece> active_pieces;
  Edit edit;
  try {
    const std::size_t extra = std::min<std::size_t>(
        match_offsets.size() * 2 + 1, kMaximumPieces);
    next_pieces.reserve(
        std::min<std::size_t>(kMaximumPieces, pieces_.size() + extra));
    std::size_t piece_index = 0;
    std::uint64_t piece_start = 0;
    std::uint64_t logical_offset = 0;
    const auto append_piece = [&next_pieces](Piece piece) {
      if (piece.length == 0) return;
      if (!next_pieces.empty()) {
        Piece &last = next_pieces.back();
        if (last.added == piece.added &&
            last.offset + last.length == piece.offset) {
          last.length += piece.length;
          return;
        }
      }
      next_pieces.push_back(piece);
    };
    const auto append_range = [&](std::uint64_t end) {
      while (piece_index < pieces_.size() && logical_offset < end) {
        const Piece &piece = pieces_[piece_index];
        const std::uint64_t piece_end = piece_start + piece.length;
        if (logical_offset >= piece_end) {
          piece_start = piece_end;
          ++piece_index;
          continue;
        }
        const std::uint64_t part_end = std::min(piece_end, end);
        append_piece({piece.added,
                      piece.offset + (logical_offset - piece_start),
                      part_end - logical_offset});
        logical_offset = part_end;
        if (logical_offset == piece_end) {
          piece_start = piece_end;
          ++piece_index;
        }
      }
    };
    const auto skip_range = [&](std::uint64_t end) {
      while (piece_index < pieces_.size() && logical_offset < end) {
        const Piece &piece = pieces_[piece_index];
        const std::uint64_t piece_end = piece_start + piece.length;
        if (logical_offset >= piece_end) {
          piece_start = piece_end;
          ++piece_index;
          continue;
        }
        logical_offset = std::min(piece_end, end);
        if (logical_offset == piece_end) {
          piece_start = piece_end;
          ++piece_index;
        }
      }
    };

    const std::uint64_t replacement_offset = added_.size();
    for (const std::uint64_t match_offset : match_offsets) {
      append_range(match_offset);
      if (!replacement.empty())
        append_piece({true, replacement_offset, replacement.size()});
      skip_range(match_offset + match_bytes);
    }
    append_range(size_bytes_);
    if (next_pieces.size() > kMaximumPieces)
      return completion(EditResult::limit_exceeded);

    edit.snapshot = true;
    edit.offset = match_offsets.front();
    edit.before_pieces = pieces_;
    edit.after_pieces = std::move(next_pieces);
    edit.before_size_bytes = size_bytes_;
    edit.after_size_bytes = size_bytes_ - removed_bytes + inserted_bytes;
    edit.before_line_count = line_count_;
    edit.after_line_count = line_count_;
    edit.before_line_count_exact = line_count_exact_;
    edit.after_line_count_exact = line_count_exact_;
    active_pieces = edit.after_pieces;
  } catch (...) {
    return completion(EditResult::out_of_memory);
  }

  const std::size_t cost = edit_cost(edit);
  if (cost > kHistoryBudgetBytes)
    return completion(EditResult::limit_exceeded);
  try {
    const std::size_t required_added_bytes = added_.size() + replacement.size();
    if (required_added_bytes > added_.capacity()) {
      std::size_t next_capacity = std::max<std::size_t>(64, added_.capacity());
      while (next_capacity < required_added_bytes) {
        if (next_capacity > kMaximumAddedBytes / 2) {
          next_capacity = kMaximumAddedBytes;
          break;
        }
        next_capacity *= 2;
      }
      added_.reserve(std::max(next_capacity, required_added_bytes));
    }
    undo_.reserve(undo_.size() + 1);
  } catch (...) {
    return completion(EditResult::out_of_memory);
  }

  clear_redo();
  while (!undo_.empty() && history_bytes_ > kHistoryBudgetBytes - cost)
    discard_oldest_undo();
  added_.insert(added_.end(), replacement.begin(), replacement.end());
  pieces_.swap(active_pieces);
  size_bytes_ = edit.after_size_bytes;
  line_count_ = edit.after_line_count;
  line_count_exact_ = edit.after_line_count_exact;
  ++revision_;
  history_bytes_ += cost;
  undo_.push_back(std::move(edit));

  EditCompletion applied = completion(EditResult::applied, true);
  applied.change_offset = match_offsets.front();
  applied.removed_bytes = removed_bytes;
  applied.inserted_bytes = inserted_bytes;
  applied.match_count = count;
  applied.reset_selection = true;
  return applied;
}

}  // namespace plainroot::editor::prototype
