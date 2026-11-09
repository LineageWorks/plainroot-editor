#include "large_document_piece_table_prototype.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <span>
#include <vector>

namespace plainroot::editor::prototype {
namespace {

constexpr std::size_t kReplaceAllScanChunkBytes = 64 * 1024;

EditResult edit_result_for_source_error(SourceError error) {
  switch (error) {
  case SourceError::out_of_memory:
    return EditResult::out_of_memory;
  case SourceError::invalid_text:
    return EditResult::invalid_text;
  case SourceError::stale_revision:
    return EditResult::stale_revision;
  case SourceError::cancelled:
    return EditResult::not_ready;
  default:
    return EditResult::io_error;
  }
}

}  // namespace

EditCompletion LargeDocumentPieceTable::replace_all(
    std::string_view needle, std::string_view replacement,
    std::uint64_t expected_revision,
    const ReplaceAllProgressCallback &progress,
    const ReplaceAllCommitGate &commit_gate, bool *cancelled,
    std::int32_t *native_error) {
  if (cancelled != nullptr) *cancelled = false;
  if (native_error != nullptr) *native_error = 0;
  if (expected_revision != revision_)
    return completion(EditResult::stale_revision);
  if (revision_ == std::numeric_limits<std::uint64_t>::max())
    return completion(EditResult::limit_exceeded);
  if (needle.empty() || needle.find('\0') != std::string_view::npos ||
      needle.find('\n') != std::string_view::npos ||
      needle.find('\r') != std::string_view::npos ||
      !valid_utf8(needle) || !valid_utf8(replacement) ||
      replacement.find('\n') != std::string_view::npos ||
      replacement.find('\r') != std::string_view::npos)
    return completion(EditResult::invalid_text);
  if (replacement.size() > kMaximumEditBytes)
    return completion(EditResult::limit_exceeded);

  std::vector<std::size_t> prefix;
  std::vector<Piece> next_pieces;
  std::vector<Piece> active_pieces;
  std::array<char, kReplaceAllScanChunkBytes> buffer{};
  Edit edit;
  EditResult build_result = EditResult::applied;
  try {
    prefix.resize(needle.size());
    for (std::size_t index = 1, matched = 0; index < needle.size(); ++index) {
      while (matched > 0 && needle[index] != needle[matched])
        matched = prefix[matched - 1];
      if (needle[index] == needle[matched]) ++matched;
      prefix[index] = matched;
    }
    next_pieces.reserve(std::min(kMaximumPieces, pieces_.size() + 1));

    std::size_t piece_index = 0;
    std::uint64_t piece_start = 0;
    std::uint64_t logical_offset = 0;
    const auto append_piece = [&](Piece piece) {
      if (piece.length == 0) return true;
      if (!next_pieces.empty()) {
        Piece &last = next_pieces.back();
        if (last.added == piece.added &&
            last.offset <= std::numeric_limits<std::uint64_t>::max() -
                               last.length &&
            last.offset + last.length == piece.offset &&
            piece.length <= std::numeric_limits<std::uint64_t>::max() -
                                last.length) {
          last.length += piece.length;
          return true;
        }
      }
      if (next_pieces.size() >= kMaximumPieces) {
        build_result = EditResult::limit_exceeded;
        return false;
      }
      if (next_pieces.size() == next_pieces.capacity()) {
        const std::size_t doubled = next_pieces.capacity() == 0
                                        ? 8
                                        : next_pieces.capacity() * 2;
        next_pieces.reserve(std::min(kMaximumPieces, doubled));
      }
      next_pieces.push_back(piece);
      return true;
    };
    const auto append_range = [&](std::uint64_t end) {
      if (end < logical_offset || end > size_bytes_) {
        build_result = EditResult::invalid_range;
        return false;
      }
      while (piece_index < pieces_.size() && logical_offset < end) {
        const Piece &piece = pieces_[piece_index];
        const std::uint64_t piece_end = piece_start + piece.length;
        if (logical_offset >= piece_end) {
          piece_start = piece_end;
          ++piece_index;
          continue;
        }
        const std::uint64_t part_end = std::min(piece_end, end);
        if (!append_piece({piece.added,
                           piece.offset + (logical_offset - piece_start),
                           part_end - logical_offset}))
          return false;
        logical_offset = part_end;
        if (logical_offset == piece_end) {
          piece_start = piece_end;
          ++piece_index;
        }
      }
      if (logical_offset != end) {
        build_result = EditResult::invalid_range;
        return false;
      }
      return true;
    };
    const auto skip_range = [&](std::uint64_t end) {
      if (end < logical_offset || end > size_bytes_) {
        build_result = EditResult::invalid_range;
        return false;
      }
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
      if (logical_offset != end) {
        build_result = EditResult::invalid_range;
        return false;
      }
      return true;
    };

    const auto report_progress = [&](std::uint64_t scanned) {
      if (!progress) return true;
      try {
        if (progress(scanned, size_bytes_)) return true;
        if (cancelled != nullptr) *cancelled = true;
        return false;
      } catch (...) {
        build_result = EditResult::out_of_memory;
        return false;
      }
    };
    if (!report_progress(0))
      return completion(build_result == EditResult::out_of_memory
                            ? build_result
                            : EditResult::not_ready);

    std::uint64_t scan_offset = 0;
    std::uint64_t match_count = 0;
    std::uint64_t removed_bytes = 0;
    std::uint64_t inserted_bytes = 0;
    std::uint64_t first_match = 0;
    std::size_t matched = 0;
    const std::uint64_t replacement_offset = added_.size();
    while (scan_offset < size_bytes_) {
      const std::size_t requested = static_cast<std::size_t>(
          std::min<std::uint64_t>(buffer.size(), size_bytes_ - scan_offset));
      std::size_t bytes_read = 0;
      std::int32_t read_native_error = 0;
      const SourceError read_error = read(
          scan_offset, std::span<char>(buffer.data(), requested), &bytes_read,
          &read_native_error);
      if (read_error != SourceError::none || bytes_read == 0) {
        if (native_error != nullptr) *native_error = read_native_error;
        return completion(read_error == SourceError::none
                              ? EditResult::io_error
                              : edit_result_for_source_error(read_error));
      }

      for (std::size_t index = 0; index < bytes_read; ++index) {
        const char value = buffer[index];
        while (matched > 0 && value != needle[matched])
          matched = prefix[matched - 1];
        if (value == needle[matched]) ++matched;
        if (matched != needle.size()) continue;

        const std::uint64_t match_end = scan_offset + index + 1;
        const std::uint64_t match_start = match_end - needle.size();
        if (!append_range(match_start)) return completion(build_result);
        if (!replacement.empty() &&
            !append_piece({true, replacement_offset, replacement.size()}))
          return completion(build_result);
        if (!skip_range(match_end)) return completion(build_result);

        if (match_count == std::numeric_limits<std::uint64_t>::max() ||
            needle.size() > size_bytes_ - removed_bytes ||
            replacement.size() >
                std::numeric_limits<std::uint64_t>::max() - inserted_bytes)
          return completion(EditResult::limit_exceeded);
        if (match_count == 0) first_match = match_start;
        ++match_count;
        removed_bytes += needle.size();
        inserted_bytes += replacement.size();
        matched = 0;
      }
      scan_offset += bytes_read;
      if (!report_progress(scan_offset))
        return completion(build_result == EditResult::out_of_memory
                              ? build_result
                              : EditResult::not_ready);
    }

    if (match_count == 0) {
      EditCompletion unchanged = completion(EditResult::applied);
      unchanged.no_op = true;
      return unchanged;
    }
    if (!append_range(size_bytes_)) return completion(build_result);
    if (replacement.size() > kMaximumAddedBytes - added_.size())
      return completion(EditResult::limit_exceeded);
    if (inserted_bytes >
        std::numeric_limits<std::uint64_t>::max() -
            (size_bytes_ - removed_bytes))
      return completion(EditResult::limit_exceeded);

    edit.snapshot = true;
    edit.offset = first_match;
    edit.before_pieces = pieces_;
    edit.after_pieces = std::move(next_pieces);
    edit.before_size_bytes = size_bytes_;
    edit.after_size_bytes = size_bytes_ - removed_bytes + inserted_bytes;
    edit.before_line_count = line_count_;
    edit.after_line_count = line_count_;
    edit.before_line_count_exact = line_count_exact_;
    edit.after_line_count_exact = line_count_exact_;
    active_pieces = edit.after_pieces;

    const std::size_t cost = edit_cost(edit);
    if (cost > kHistoryBudgetBytes)
      return completion(EditResult::limit_exceeded);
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

    if (commit_gate) {
      try {
        if (!commit_gate()) {
          if (cancelled != nullptr) *cancelled = true;
          return completion(EditResult::not_ready);
        }
      } catch (...) {
        return completion(EditResult::out_of_memory);
      }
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
    applied.change_offset = first_match;
    applied.removed_bytes = removed_bytes;
    applied.inserted_bytes = inserted_bytes;
    applied.match_count = match_count;
    applied.reset_selection = true;
    return applied;
  } catch (...) {
    return completion(EditResult::out_of_memory);
  }
}

}  // namespace plainroot::editor::prototype
