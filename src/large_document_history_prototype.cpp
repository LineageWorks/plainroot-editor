#include "large_document_history_prototype.hpp"

#include <limits>
#include <utility>

namespace plainroot::editor::prototype {

HistoryRecordResult BoundedEditHistory::record(EditDelta edit) {
  const std::size_t edit_cost = cost(edit);
  clear_redo();
  if (edit_cost > byte_budget_) {
    clear_all();
    return HistoryRecordResult::not_undoable;
  }

  while (!undo_.empty() && accounted_bytes_ > byte_budget_ - edit_cost)
    discard_oldest_undo();

  try {
    undo_.push_back(std::move(edit));
  } catch (...) {
    return HistoryRecordResult::out_of_memory;
  }
  accounted_bytes_ += edit_cost;
  return HistoryRecordResult::recorded;
}

bool BoundedEditHistory::undo(const EditDelta **edit) {
  if (edit == nullptr || undo_.empty())
    return false;
  try {
    redo_.push_back(std::move(undo_.back()));
  } catch (...) {
    return false;
  }
  undo_.pop_back();
  *edit = &redo_.back();
  return true;
}

bool BoundedEditHistory::redo(const EditDelta **edit) {
  if (edit == nullptr || redo_.empty())
    return false;
  try {
    undo_.push_back(std::move(redo_.back()));
  } catch (...) {
    return false;
  }
  redo_.pop_back();
  *edit = &undo_.back();
  return true;
}

std::size_t BoundedEditHistory::cost(const EditDelta &edit) {
  const std::size_t maximum = std::numeric_limits<std::size_t>::max();
  const std::size_t payload =
      edit.removed.capacity() + edit.inserted.capacity();
  if (payload < edit.removed.capacity() ||
      payload > maximum - sizeof(EditDelta))
    return maximum;
  return sizeof(EditDelta) + payload;
}

void BoundedEditHistory::clear_redo() {
  for (const auto &edit : redo_)
    accounted_bytes_ -= cost(edit);
  redo_.clear();
}

void BoundedEditHistory::discard_oldest_undo() {
  if (undo_.empty())
    return;
  accounted_bytes_ -= cost(undo_.front());
  undo_.erase(undo_.begin());
}

void BoundedEditHistory::clear_all() {
  undo_.clear();
  redo_.clear();
  accounted_bytes_ = 0;
}

} // namespace plainroot::editor::prototype
