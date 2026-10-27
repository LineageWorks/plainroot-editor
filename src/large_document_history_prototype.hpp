#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace plainroot::editor::prototype {

struct EditDelta final {
  std::uint64_t byte_offset = 0;
  std::vector<char> removed;
  std::vector<char> inserted;
};

enum class HistoryRecordResult {
  recorded,
  not_undoable,
  out_of_memory,
};

/* Measures retained edit payload and record headers against a fixed history
 * budget. An edit larger than the budget forms a history barrier. */
class BoundedEditHistory final {
public:
  explicit BoundedEditHistory(std::size_t byte_budget)
      : byte_budget_(byte_budget) {}

  HistoryRecordResult record(EditDelta edit);
  /* Returned pointers refer to retained history and expire on the next
   * mutation of this object. */
  bool undo(const EditDelta **edit);
  bool redo(const EditDelta **edit);

  std::size_t byte_budget() const { return byte_budget_; }
  std::size_t accounted_bytes() const { return accounted_bytes_; }
  std::size_t undo_count() const { return undo_.size(); }
  std::size_t redo_count() const { return redo_.size(); }

private:
  static std::size_t cost(const EditDelta &edit);
  void clear_redo();
  void discard_oldest_undo();
  void clear_all();

  const std::size_t byte_budget_;
  std::size_t accounted_bytes_ = 0;
  std::vector<EditDelta> undo_;
  std::vector<EditDelta> redo_;
};

} // namespace plainroot::editor::prototype
