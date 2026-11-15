#include "large_document_piece_table_prototype.hpp"

#include "large_document_source_internal.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>

namespace plainroot::editor::prototype {
using detail::accept_utf8_byte;

LargeDocumentPieceTable::LargeDocumentPieceTable(std::uint64_t original_bytes,
                                                 OriginalRead read)
    : original_read_(std::move(read)), size_bytes_(original_bytes) {
  if (original_bytes != 0)
    pieces_.push_back({false, 0, original_bytes});
  saved_pieces_ = pieces_;
  saved_size_bytes_ = original_bytes;
}

bool LargeDocumentPieceTable::prepare_checkpoint() {
  try {
    prepared_saved_pieces_ = pieces_;
  } catch (...) {
    discard_checkpoint();
    return false;
  }
  prepared_saved_added_bytes_ = added_.size();
  return true;
}

void LargeDocumentPieceTable::commit_checkpoint() noexcept {
  saved_pieces_.swap(prepared_saved_pieces_);
  saved_added_bytes_ = prepared_saved_added_bytes_;
  saved_size_bytes_ = size_bytes_;
  saved_line_count_ = line_count_;
  saved_line_count_exact_ = line_count_exact_;
  discard_checkpoint();
}

void LargeDocumentPieceTable::discard_checkpoint() noexcept {
  std::vector<Piece>().swap(prepared_saved_pieces_);
  prepared_saved_added_bytes_ = 0;
}

EditCompletion LargeDocumentPieceTable::revert(
    std::uint64_t expected_revision) {
  if (expected_revision != revision_)
    return completion(EditResult::stale_revision);
  if (revision_ == std::numeric_limits<std::uint64_t>::max() ||
      saved_added_bytes_ > added_.size())
    return completion(EditResult::limit_exceeded);

  std::vector<Piece> restored;
  try {
    restored = saved_pieces_;
  } catch (...) {
    return completion(EditResult::out_of_memory);
  }

  pieces_.swap(restored);
  added_.resize(saved_added_bytes_);
  std::vector<Edit>().swap(undo_);
  std::vector<Edit>().swap(redo_);
  history_bytes_ = 0;
  size_bytes_ = saved_size_bytes_;
  line_count_ = saved_line_count_;
  line_count_exact_ = saved_line_count_exact_;
  ++revision_;
  return completion(EditResult::applied);
}

SourceError LargeDocumentPieceTable::read(std::uint64_t offset,
                                          std::span<char> destination,
                                          std::size_t *bytes_read,
                                          std::int32_t *native_error) {
  return read_pieces(pieces_, offset, destination, bytes_read, native_error);
}

void LargeDocumentPieceTable::set_line_count(std::uint64_t line_count) {
  line_count_ = std::max<std::uint64_t>(1, line_count);
  line_count_exact_ = true;
}

void LargeDocumentPieceTable::set_known_line_count(std::uint64_t line_count) {
  line_count_ = std::max<std::uint64_t>(1, line_count);
  line_count_exact_ = false;
}

EditCompletion LargeDocumentPieceTable::replace(
    std::uint64_t offset, std::uint64_t remove_bytes, std::string_view inserted,
    std::uint64_t expected_revision) {
  if (expected_revision != revision_)
    return completion(EditResult::stale_revision);
  if (revision_ == std::numeric_limits<std::uint64_t>::max())
    return completion(EditResult::limit_exceeded);
  if (offset > size_bytes_ || remove_bytes > size_bytes_ - offset ||
      inserted.size() > kMaximumEditBytes)
    return completion(EditResult::invalid_range);
  if (!valid_utf8(inserted))
    return completion(EditResult::invalid_text);

  bool start_boundary = false;
  bool end_boundary = false;
  std::int32_t native_error = 0;
  if (!boundary(offset, &start_boundary, &native_error) ||
      !boundary(offset + remove_bytes, &end_boundary, &native_error))
    return completion(EditResult::io_error);
  if (!start_boundary || !end_boundary)
    return completion(EditResult::invalid_range);

  const std::uint64_t added_size = static_cast<std::uint64_t>(added_.size());
  if (inserted.size() > kMaximumAddedBytes - added_.size())
    return completion(EditResult::limit_exceeded);
  const std::uint64_t inserted_size = inserted.size();
  if (inserted_size > std::numeric_limits<std::uint64_t>::max() -
                          (size_bytes_ - remove_bytes))
    return completion(EditResult::limit_exceeded);
  const std::uint64_t next_size = size_bytes_ - remove_bytes + inserted_size;

  std::uint64_t next_line_count = 0;
  const EditResult line_result =
      line_count_after(offset, remove_bytes, inserted, nullptr, inserted_size,
                       &next_line_count, &native_error);
  if (line_result != EditResult::applied)
    return completion(line_result);

  std::vector<Piece> inserted_pieces;
  std::vector<Piece> removed_pieces;
  std::vector<Piece> next_pieces;
  try {
    if (!inserted.empty())
      inserted_pieces.push_back({true, added_size, inserted_size});
    const SourceError splice_error =
        build_splice(offset, remove_bytes, inserted_pieces, &removed_pieces,
                     &next_pieces);
    if (splice_error != SourceError::none)
      return completion(splice_error == SourceError::out_of_memory
                            ? EditResult::out_of_memory
                            : EditResult::invalid_range);
    if (next_pieces.size() > kMaximumPieces)
      return completion(EditResult::limit_exceeded);
  } catch (...) {
    return completion(EditResult::out_of_memory);
  }

  Edit edit;
  edit.offset = offset;
  edit.removed = std::move(removed_pieces);
  edit.inserted = std::move(inserted_pieces);
  const std::size_t cost = edit_cost(edit);
  const bool undoable = cost <= kHistoryBudgetBytes;

  try {
    const std::size_t required_added_bytes = added_.size() + inserted.size();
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
    if (undoable)
      undo_.reserve(undo_.size() + 1);
  } catch (...) {
    return completion(EditResult::out_of_memory);
  }

  if (undoable) {
    clear_redo();
    while (!undo_.empty() && history_bytes_ > kHistoryBudgetBytes - cost)
      discard_oldest_undo();
  }

  added_.insert(added_.end(), inserted.begin(), inserted.end());
  pieces_.swap(next_pieces);
  size_bytes_ = next_size;
  line_count_ = next_line_count;
  ++revision_;
  if (undoable) {
    history_bytes_ += cost;
    undo_.push_back(std::move(edit));
  } else {
    clear_history();
  }
  EditCompletion applied = completion(EditResult::applied, undoable);
  applied.change_offset = offset;
  applied.removed_bytes = remove_bytes;
  applied.inserted_bytes = inserted_size;
  return applied;
}

EditCompletion LargeDocumentPieceTable::undo(std::uint64_t expected_revision) {
  return apply_history(&undo_, &redo_, expected_revision, EditResult::no_undo);
}

EditCompletion LargeDocumentPieceTable::redo(std::uint64_t expected_revision) {
  return apply_history(&redo_, &undo_, expected_revision, EditResult::no_redo);
}

LargeDocumentMemoryProfile LargeDocumentPieceTable::memory_profile() const {
  LargeDocumentMemoryProfile profile;
  profile.inserted_text_capacity_bytes = added_.capacity();
  profile.piece_descriptor_capacity_bytes =
      (pieces_.capacity() + saved_pieces_.capacity() +
       prepared_saved_pieces_.capacity()) *
      sizeof(Piece);
  profile.history_capacity_bytes =
      (undo_.capacity() + redo_.capacity()) * sizeof(Edit);
  const auto add_history_piece_capacity = [&profile](const auto &history) {
    for (const Edit &edit : history)
      profile.history_capacity_bytes +=
          (edit.removed.capacity() + edit.inserted.capacity() +
           edit.before_pieces.capacity() + edit.after_pieces.capacity()) *
          sizeof(Piece);
  };
  add_history_piece_capacity(undo_);
  add_history_piece_capacity(redo_);
  return profile;
}

std::size_t LargeDocumentPieceTable::edit_cost(const Edit &edit) {
  constexpr std::size_t kHeader = sizeof(Edit);
  std::size_t descriptors = edit.removed.capacity();
  if (edit.inserted.capacity() >
      std::numeric_limits<std::size_t>::max() - descriptors)
    return std::numeric_limits<std::size_t>::max();
  descriptors += edit.inserted.capacity();
  if (edit.before_pieces.capacity() >
      std::numeric_limits<std::size_t>::max() - descriptors)
    return std::numeric_limits<std::size_t>::max();
  descriptors += edit.before_pieces.capacity();
  if (edit.after_pieces.capacity() >
      std::numeric_limits<std::size_t>::max() - descriptors)
    return std::numeric_limits<std::size_t>::max();
  descriptors += edit.after_pieces.capacity();
  if (descriptors >
      (std::numeric_limits<std::size_t>::max() - kHeader) / sizeof(Piece))
    return std::numeric_limits<std::size_t>::max();
  return kHeader + descriptors * sizeof(Piece);
}

std::uint64_t LargeDocumentPieceTable::pieces_length(
    const std::vector<Piece> &pieces, bool *valid) {
  if (valid != nullptr)
    *valid = false;
  std::uint64_t length = 0;
  for (const Piece &piece : pieces) {
    if (piece.length > std::numeric_limits<std::uint64_t>::max() - length)
      return 0;
    length += piece.length;
  }
  if (valid != nullptr)
    *valid = true;
  return length;
}

bool LargeDocumentPieceTable::valid_utf8(std::string_view text) {
  std::uint32_t codepoint = 0;
  std::uint32_t minimum = 0;
  std::uint8_t remaining = 0;
  for (const unsigned char value : text) {
    if (value == 0 ||
        !accept_utf8_byte(value, &codepoint, &minimum, &remaining))
      return false;
  }
  return remaining == 0;
}

void LargeDocumentPieceTable::clear_redo() {
  for (const Edit &edit : redo_)
    history_bytes_ -= edit_cost(edit);
  redo_.clear();
}

void LargeDocumentPieceTable::discard_oldest_undo() {
  if (undo_.empty())
    return;
  history_bytes_ -= edit_cost(undo_.front());
  undo_.erase(undo_.begin());
}

void LargeDocumentPieceTable::clear_history() {
  undo_.clear();
  redo_.clear();
  history_bytes_ = 0;
}

EditCompletion LargeDocumentPieceTable::completion(EditResult result,
                                                   bool undoable) const {
  EditCompletion value;
  value.result = result;
  value.document_revision = revision_;
  value.document_bytes = size_bytes_;
  value.line_count = line_count_;
  value.line_count_exact = line_count_exact_;
  value.undoable = undoable;
  return value;
}

SourceError LargeDocumentPieceTable::read_pieces(
    const std::vector<Piece> &pieces, std::uint64_t offset,
    std::span<char> destination, std::size_t *bytes_read,
    std::int32_t *native_error) {
  if (bytes_read == nullptr)
    return SourceError::io_error;
  *bytes_read = 0;
  bool valid = false;
  const std::uint64_t total_bytes = pieces_length(pieces, &valid);
  if (!valid || offset > total_bytes)
    return SourceError::out_of_range;
  if (destination.empty() || offset == total_bytes)
    return SourceError::none;

  std::uint64_t piece_start = 0;
  for (const Piece &piece : pieces) {
    const std::uint64_t piece_end = piece_start + piece.length;
    if (offset < piece_end && *bytes_read < destination.size()) {
      const std::uint64_t in_piece = offset > piece_start
                                         ? offset - piece_start
                                         : 0;
      const std::uint64_t available = piece.length - in_piece;
      const std::size_t requested = static_cast<std::size_t>(
          std::min<std::uint64_t>(available, destination.size() - *bytes_read));
      std::span<char> output = destination.subspan(*bytes_read, requested);
      if (piece.added) {
        if (piece.offset + in_piece > added_.size() ||
            requested > added_.size() -
                            static_cast<std::size_t>(piece.offset + in_piece))
          return SourceError::io_error;
        std::memcpy(output.data(),
                    added_.data() + static_cast<std::size_t>(piece.offset + in_piece),
                    requested);
        *bytes_read += requested;
      } else {
        std::size_t copied = 0;
        while (copied < requested) {
          std::size_t chunk = 0;
          const SourceError error = original_read_(
              piece.offset + in_piece + copied, output.subspan(copied), &chunk,
              native_error);
          if (error != SourceError::none)
            return error;
          if (chunk == 0)
            return SourceError::io_error;
          copied += chunk;
          *bytes_read += chunk;
        }
      }
      offset += requested;
    }
    piece_start = piece_end;
  }
  return SourceError::none;
}

SourceError LargeDocumentPieceTable::build_splice(
    std::uint64_t offset, std::uint64_t remove_bytes,
    const std::vector<Piece> &replacement, std::vector<Piece> *removed,
    std::vector<Piece> *result) const {
  if (removed == nullptr || result == nullptr || offset > size_bytes_ ||
      remove_bytes > size_bytes_ - offset)
    return SourceError::out_of_range;
  removed->clear();
  result->clear();
  const std::uint64_t remove_end = offset + remove_bytes;
  try {
    result->reserve(pieces_.size() + replacement.size() + 2);
    std::vector<Piece> before;
    std::vector<Piece> after;
    before.reserve(pieces_.size() + 1);
    after.reserve(pieces_.size() + 1);
    std::uint64_t logical = 0;
    for (const Piece &piece : pieces_) {
      const std::uint64_t piece_end = logical + piece.length;
      const std::uint64_t left_end = std::min(piece_end, offset);
      if (left_end > logical)
        before.push_back({piece.added, piece.offset, left_end - logical});

      const std::uint64_t middle_start = std::max(logical, offset);
      const std::uint64_t middle_end = std::min(piece_end, remove_end);
      if (middle_end > middle_start)
        removed->push_back({piece.added,
                            piece.offset + (middle_start - logical),
                            middle_end - middle_start});

      const std::uint64_t right_start = std::max(logical, remove_end);
      if (piece_end > right_start)
        after.push_back({piece.added,
                         piece.offset + (right_start - logical),
                         piece_end - right_start});
      logical = piece_end;
    }

    result->insert(result->end(), before.begin(), before.end());
    result->insert(result->end(), replacement.begin(), replacement.end());
    result->insert(result->end(), after.begin(), after.end());
  } catch (...) {
    return SourceError::out_of_memory;
  }
  return SourceError::none;
}

EditResult LargeDocumentPieceTable::line_count_after(
    std::uint64_t offset, std::uint64_t remove_bytes, std::string_view inserted,
    const std::vector<Piece> *replacement, std::uint64_t replacement_bytes,
    std::uint64_t *line_count, std::int32_t *native_error) {
  if (line_count == nullptr || offset > size_bytes_ ||
      remove_bytes > size_bytes_ - offset)
    return EditResult::invalid_range;

  const std::uint64_t context_start = offset == 0 ? 0 : offset - 1;
  const std::uint64_t removed_end = offset + remove_bytes;
  const std::uint64_t context_end =
      removed_end == size_bytes_ ? size_bytes_ : removed_end + 1;
  const bool replacing_indexed_document =
      offset == 0 && remove_bytes == size_bytes_ && line_count_exact_;
  struct BreakCounter final {
    std::uint64_t breaks = 0;
    bool pending_cr = false;
  };
  constexpr std::size_t kCountChunkBytes = 64 * 1024;
  std::array<char, kCountChunkBytes> buffer{};
  const auto consume = [](BreakCounter *counter,
                          std::span<const char> bytes) {
    if (counter == nullptr) return false;
    for (const char byte : bytes) {
      if (counter->pending_cr) {
        counter->pending_cr = false;
        if (byte == '\n') continue;
      }
      if (byte == '\r') {
        if (counter->breaks == std::numeric_limits<std::uint64_t>::max())
          return false;
        ++counter->breaks;
        counter->pending_cr = true;
      } else if (byte == '\n') {
        if (counter->breaks == std::numeric_limits<std::uint64_t>::max())
          return false;
        ++counter->breaks;
      }
    }
    return true;
  };
  const auto count_current_range = [&](std::uint64_t range_offset,
                                       std::uint64_t range_bytes,
                                       BreakCounter *counter) {
    while (range_bytes != 0) {
      const std::size_t request_bytes = static_cast<std::size_t>(
          std::min<std::uint64_t>(range_bytes, buffer.size()));
      std::size_t bytes_read = 0;
      const SourceError error = read(
          range_offset, std::span<char>(buffer.data(), request_bytes),
          &bytes_read, native_error);
      if (error != SourceError::none || bytes_read == 0 ||
          bytes_read > request_bytes)
        return EditResult::io_error;
      if (!consume(counter,
                   std::span<const char>(buffer.data(), bytes_read)))
        return EditResult::limit_exceeded;
      range_offset += bytes_read;
      range_bytes -= bytes_read;
    }
    return EditResult::applied;
  };

  BreakCounter old_counter;
  BreakCounter new_counter;
  if (replacing_indexed_document) {
    old_counter.breaks = line_count_ - 1;
  } else {
    const EditResult old_count_result = count_current_range(
        context_start, context_end - context_start, &old_counter);
    if (old_count_result != EditResult::applied) return old_count_result;
  }

  const std::uint64_t left_bytes = offset - context_start;
  const std::uint64_t right_bytes = context_end - removed_end;
  if (left_bytes != 0) {
    const EditResult result =
        count_current_range(context_start, left_bytes, &new_counter);
    if (result != EditResult::applied) return result;
  }

  if (replacement != nullptr) {
    std::uint64_t replacement_offset = 0;
    std::uint64_t replacement_remaining = replacement_bytes;
    while (replacement_remaining != 0) {
      const std::size_t request_bytes = static_cast<std::size_t>(
          std::min<std::uint64_t>(replacement_remaining, buffer.size()));
      std::size_t bytes_read = 0;
      const SourceError error = read_pieces(
          *replacement, replacement_offset,
          std::span<char>(buffer.data(), request_bytes), &bytes_read,
          native_error);
      if (error != SourceError::none || bytes_read == 0 ||
          bytes_read > request_bytes)
        return EditResult::io_error;
      if (!consume(&new_counter,
                   std::span<const char>(buffer.data(), bytes_read)))
        return EditResult::limit_exceeded;
      replacement_offset += bytes_read;
      replacement_remaining -= bytes_read;
    }
  } else {
    if (inserted.size() != replacement_bytes)
      return EditResult::invalid_range;
    if (!consume(&new_counter, inserted))
      return EditResult::limit_exceeded;
  }

  if (right_bytes != 0) {
    const EditResult result =
        count_current_range(removed_end, right_bytes, &new_counter);
    if (result != EditResult::applied) return result;
  }

  const std::uint64_t old_breaks = old_counter.breaks;
  const std::uint64_t new_breaks = new_counter.breaks;
  if (old_breaks > line_count_ - 1 ||
      new_breaks > std::numeric_limits<std::uint64_t>::max() -
                       (line_count_ - 1 - old_breaks))
    return EditResult::invalid_range;
  *line_count = line_count_ - old_breaks + new_breaks;
  return EditResult::applied;
}

EditCompletion LargeDocumentPieceTable::apply_history(
    std::vector<Edit> *from, std::vector<Edit> *to,
    std::uint64_t expected_revision, EditResult empty_result) {
  if (expected_revision != revision_)
    return completion(EditResult::stale_revision);
  if (from == nullptr || to == nullptr || from->empty())
    return completion(empty_result);
  if (revision_ == std::numeric_limits<std::uint64_t>::max())
    return completion(EditResult::limit_exceeded);

  const Edit &edit = from->back();
  const bool undoing = from == &undo_;
  if (edit.snapshot) {
    std::vector<Piece> restored;
    try {
      restored = undoing ? edit.before_pieces : edit.after_pieces;
      to->reserve(to->size() + 1);
    } catch (...) {
      return completion(EditResult::out_of_memory);
    }

    const std::uint64_t previous_size = size_bytes_;
    to->push_back(std::move(from->back()));
    from->pop_back();
    const Edit &snapshot = to->back();
    pieces_.swap(restored);
    size_bytes_ = undoing ? snapshot.before_size_bytes
                          : snapshot.after_size_bytes;
    line_count_ = undoing ? snapshot.before_line_count
                          : snapshot.after_line_count;
    line_count_exact_ = undoing ? snapshot.before_line_count_exact
                                : snapshot.after_line_count_exact;
    ++revision_;
    EditCompletion applied = completion(EditResult::applied, true);
    applied.removed_bytes = previous_size;
    applied.inserted_bytes = size_bytes_;
    applied.reset_selection = true;
    return applied;
  }

  const std::uint64_t change_offset = edit.offset;
  const std::vector<Piece> &removed = undoing ? edit.inserted : edit.removed;
  const std::vector<Piece> &inserted = undoing ? edit.removed : edit.inserted;
  bool valid = false;
  const std::uint64_t remove_bytes = pieces_length(removed, &valid);
  if (!valid)
    return completion(EditResult::invalid_range);
  const std::uint64_t insert_bytes = pieces_length(inserted, &valid);
  if (!valid)
    return completion(EditResult::limit_exceeded);

  std::uint64_t next_lines = 0;
  std::int32_t native_error = 0;
  const EditResult line_result = line_count_after(
      edit.offset, remove_bytes, {}, &inserted, insert_bytes, &next_lines,
      &native_error);
  if (line_result != EditResult::applied)
    return completion(line_result);

  std::vector<Piece> ignored_removed;
  std::vector<Piece> next_pieces;
  try {
    const SourceError splice_error =
        build_splice(edit.offset, remove_bytes, inserted, &ignored_removed,
                     &next_pieces);
    if (splice_error != SourceError::none)
      return completion(splice_error == SourceError::out_of_memory
                            ? EditResult::out_of_memory
                            : EditResult::invalid_range);
    if (next_pieces.size() > kMaximumPieces)
      return completion(EditResult::limit_exceeded);
    to->reserve(to->size() + 1);
  } catch (...) {
    return completion(EditResult::out_of_memory);
  }

  const std::uint64_t next_size = size_bytes_ - remove_bytes + insert_bytes;
  to->push_back(std::move(from->back()));
  from->pop_back();
  pieces_.swap(next_pieces);
  size_bytes_ = next_size;
  line_count_ = next_lines;
  ++revision_;
  EditCompletion applied = completion(EditResult::applied, true);
  applied.change_offset = change_offset;
  applied.removed_bytes = remove_bytes;
  applied.inserted_bytes = insert_bytes;
  return applied;
}

bool LargeDocumentPieceTable::boundary(std::uint64_t offset,
                                       bool *is_boundary,
                                       std::int32_t *native_error) {
  if (is_boundary == nullptr || offset > size_bytes_)
    return false;
  *is_boundary = true;
  if (offset == 0 || offset == size_bytes_)
    return true;
  char value = 0;
  std::size_t got = 0;
  if (read(offset, std::span<char>(&value, 1), &got, native_error) !=
          SourceError::none ||
      got != 1)
    return false;
  *is_boundary = (static_cast<unsigned char>(value) & 0xc0) != 0x80;
  return true;
}

const char *edit_result_name(EditResult result) {
  switch (result) {
  case EditResult::applied:
    return "applied";
  case EditResult::not_ready:
    return "not-ready";
  case EditResult::stale_revision:
    return "stale-revision";
  case EditResult::invalid_range:
    return "invalid-range";
  case EditResult::invalid_text:
    return "invalid-text";
  case EditResult::limit_exceeded:
    return "limit-exceeded";
  case EditResult::no_undo:
    return "no-undo";
  case EditResult::no_redo:
    return "no-redo";
  case EditResult::out_of_memory:
    return "out-of-memory";
  case EditResult::io_error:
    return "io-error";
  }
  return "unknown";
}

} // namespace plainroot::editor::prototype
