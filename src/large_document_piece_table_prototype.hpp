#pragma once

#include "large_document_source_prototype.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <span>
#include <string_view>
#include <vector>

namespace plainroot::editor::prototype {

class LargeDocumentSource;

/* Private, worker-owned piece table. Original bytes remain in the opened file;
 * inserted bytes live in a bounded append-only arena. History stores piece
 * references, not duplicate text. */
class LargeDocumentPieceTable final {
public:
  using OriginalRead = std::function<SourceError(
      std::uint64_t, std::span<char>, std::size_t *, std::int32_t *)>;
  using ReplaceAllProgressCallback =
      std::function<bool(std::uint64_t scanned, std::uint64_t total)>;
  using ReplaceAllCommitGate = std::function<bool()>;

  static constexpr std::size_t kMaximumEditBytes = 1024 * 1024;
  static constexpr std::size_t kMaximumAddedBytes = 12 * 1024 * 1024;
  static constexpr std::size_t kMaximumPieces = 65536;
  /* The active history payload is charged once. Undo and redo vectors can
   * retain descriptor capacity simultaneously, so this leaves room for both. */
  static constexpr std::size_t kHistoryBudgetBytes = 4 * 1024 * 1024;

  LargeDocumentPieceTable(std::uint64_t original_bytes, OriginalRead read);

  SourceError read(std::uint64_t offset, std::span<char> destination,
                   std::size_t *bytes_read, std::int32_t *native_error);
  void set_known_line_count(std::uint64_t line_count);
  void set_line_count(std::uint64_t line_count);
  EditCompletion replace(std::uint64_t offset, std::uint64_t remove_bytes,
                         std::string_view inserted,
                         std::uint64_t expected_revision);
  EditCompletion replace_all(
      std::string_view needle, std::string_view replacement,
      std::uint64_t expected_revision,
      const ReplaceAllProgressCallback &progress = {},
      const ReplaceAllCommitGate &commit_gate = {}, bool *cancelled = nullptr,
      std::int32_t *native_error = nullptr);
  EditCompletion undo(std::uint64_t expected_revision);
  EditCompletion redo(std::uint64_t expected_revision);

  std::uint64_t revision() const { return revision_; }
  std::uint64_t size_bytes() const { return size_bytes_; }
  std::uint64_t line_count() const { return line_count_; }
  bool line_count_exact() const { return line_count_exact_; }
  std::size_t add_buffer_bytes() const { return added_.size(); }
  std::size_t piece_count() const { return pieces_.size(); }
  std::size_t history_bytes() const { return history_bytes_; }
  std::size_t undo_count() const { return undo_.size(); }
  std::size_t redo_count() const { return redo_.size(); }
  LargeDocumentMemoryProfile memory_profile() const;

private:
  friend class LargeDocumentSource;

  struct Piece final {
    bool added = false;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
  };

  bool prepare_checkpoint();
  void commit_checkpoint() noexcept;
  void discard_checkpoint() noexcept;
  EditCompletion revert(std::uint64_t expected_revision);

  struct Edit final {
    std::uint64_t offset = 0;
    std::vector<Piece> removed;
    std::vector<Piece> inserted;
    std::vector<Piece> before_pieces;
    std::vector<Piece> after_pieces;
    std::uint64_t before_size_bytes = 0;
    std::uint64_t after_size_bytes = 0;
    std::uint64_t before_line_count = 1;
    std::uint64_t after_line_count = 1;
    bool before_line_count_exact = false;
    bool after_line_count_exact = false;
    bool snapshot = false;
  };

  static std::size_t edit_cost(const Edit &edit);
  static std::uint64_t pieces_length(const std::vector<Piece> &pieces,
                                     bool *valid);
  static bool valid_utf8(std::string_view text);
  void clear_redo();
  void discard_oldest_undo();
  void clear_history();
  EditCompletion completion(EditResult result, bool undoable = false) const;
  SourceError read_pieces(const std::vector<Piece> &pieces,
                          std::uint64_t offset, std::span<char> destination,
                          std::size_t *bytes_read,
                          std::int32_t *native_error);
  SourceError build_splice(std::uint64_t offset, std::uint64_t remove_bytes,
                           const std::vector<Piece> &replacement,
                           std::vector<Piece> *removed,
                           std::vector<Piece> *result) const;
  EditResult line_count_after(std::uint64_t offset,
                              std::uint64_t remove_bytes,
                              std::string_view inserted,
                              const std::vector<Piece> *replacement,
                              std::uint64_t replacement_bytes,
                              std::uint64_t *line_count,
                              std::int32_t *native_error);
  EditCompletion apply_history(std::vector<Edit> *from,
                               std::vector<Edit> *to,
                               std::uint64_t expected_revision,
                               EditResult empty_result);
  bool boundary(std::uint64_t offset, bool *is_boundary,
                std::int32_t *native_error);

  OriginalRead original_read_;
  std::vector<char> added_;
  std::vector<Piece> pieces_;
  std::vector<Piece> saved_pieces_;
  std::vector<Piece> prepared_saved_pieces_;
  std::vector<Edit> undo_;
  std::vector<Edit> redo_;
  std::uint64_t size_bytes_ = 0;
  std::uint64_t line_count_ = 1;
  std::uint64_t revision_ = 1;
  std::size_t history_bytes_ = 0;
  std::size_t saved_added_bytes_ = 0;
  std::size_t prepared_saved_added_bytes_ = 0;
  std::uint64_t saved_size_bytes_ = 0;
  std::uint64_t saved_line_count_ = 1;
  bool saved_line_count_exact_ = false;
  bool line_count_exact_ = false;
};

const char *edit_result_name(EditResult result);

} // namespace plainroot::editor::prototype
