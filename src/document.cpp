#include "document.hpp"


#include <algorithm>
#include <utility>

namespace plainroot::editor {
namespace {

bool boundary(std::string_view text, std::size_t offset) {
  return offset <= text.size() &&
         (offset == text.size() ||
          (static_cast<unsigned char>(text[offset]) & 0xc0U) != 0x80U);
}

std::size_t previous_boundary(std::string_view text, std::size_t offset) {
  while (offset > 0 && !boundary(text, offset)) --offset;
  return offset;
}

bool is_continuation(unsigned char value) {
  return (value & 0xc0U) == 0x80U;
}

}  // namespace

bool Document::ascii_only() const {
  return std::all_of(text_.begin(), text_.end(), [](unsigned char value) {
    return value < 0x80U;
  });
}

void Document::new_document() {
  mount_lease_ = MountLease{};
  path_.clear();
  text_.clear();
  saved_text_.clear();
  saved_bytes_.clear();
  newline_ = "\n";
  has_bom_ = false;
  saved_file_exists_ = false;
  selection_ = {};
  clear_history();
}

bool Document::holds_filesystem_mount() const { return mount_lease_.active(); }

void Document::revert() {
  text_ = saved_text_;
  selection_ = {text_.size(), text_.size()};
  clear_history();
}

bool Document::accept_widget_edit(std::string_view next_text,
                                  Selection next_selection) {
  if (next_text.find('\0') != std::string_view::npos) return false;
  next_selection.anchor = std::min(next_selection.anchor, next_text.size());
  next_selection.cursor = std::min(next_selection.cursor, next_text.size());
  if (!boundary(next_text, next_selection.anchor) ||
      !boundary(next_text, next_selection.cursor))
    return false;

  std::size_t prefix = 0;
  while (prefix < text_.size() && prefix < next_text.size() &&
         text_[prefix] == next_text[prefix])
    ++prefix;
  prefix = previous_boundary(text_, prefix);
  prefix = previous_boundary(next_text, prefix);

  std::size_t suffix = 0;
  while (suffix < text_.size() - prefix &&
         suffix < next_text.size() - prefix &&
         text_[text_.size() - suffix - 1] ==
             next_text[next_text.size() - suffix - 1])
    ++suffix;
  std::size_t old_end = text_.size() - suffix;
  std::size_t new_end = next_text.size() - suffix;
  while ((!boundary(text_, old_end) || !boundary(next_text, new_end)) &&
         old_end > prefix && new_end > prefix) {
    --old_end;
    --new_end;
  }
  if (!boundary(text_, old_end) || !boundary(next_text, new_end)) return false;

  if (prefix == old_end && prefix == new_end) {
    selection_ = next_selection;
    return true;
  }

  try {
    Edit edit;
    edit.start = prefix;
    edit.removed = text_.substr(prefix, old_end - prefix);
    edit.inserted.assign(next_text.substr(prefix, new_end - prefix));
    edit.before = selection_;
    edit.after = next_selection;
    edit.time = std::chrono::steady_clock::now();
    std::string updated_text(next_text);
    if (!record_edit(std::move(edit))) return false;
    text_.swap(updated_text);
    selection_ = next_selection;
    return true;
  } catch (...) {
    return false;
  }
}

bool Document::replace_range(std::size_t begin, std::size_t end,
                             std::string_view replacement,
                             Selection next_selection) {
  if (begin > end || end > text_.size() || !boundary(text_, begin) ||
      !boundary(text_, end) || replacement.find('\0') != std::string_view::npos)
    return false;
  try {
    std::string next = text_;
    next.replace(begin, end - begin, replacement);
    return accept_widget_edit(next, next_selection);
  } catch (...) {
    return false;
  }
}

bool Document::replace_all(std::string_view needle,
                           std::string_view replacement,
                           Selection next_selection,
                           std::size_t* replaced_count) {
  if (replaced_count != nullptr) *replaced_count = 0;
  if (needle.empty() || replacement.find('\0') != std::string_view::npos)
    return false;
  try {
    std::string next = text_;
    std::size_t count = 0;
    std::size_t offset = 0;
    while ((offset = next.find(needle, offset)) != std::string::npos) {
      next.replace(offset, needle.size(), replacement);
      offset += replacement.size();
      ++count;
    }
    if (replaced_count != nullptr) *replaced_count = count;
    if (count == 0) return true;
    next_selection.anchor = std::min(next_selection.anchor, next.size());
    next_selection.cursor = std::min(next_selection.cursor, next.size());
    return accept_widget_edit(next, next_selection);
  } catch (...) {
    return false;
  }
}

bool Document::record_edit(Edit edit) {
  const auto merge_window = std::chrono::milliseconds(650);
  if (!undo_.empty()) {
    auto& previous = undo_.back();
    const bool recent = edit.time - previous.time <= merge_window;
    if (recent && previous.removed.empty() && edit.removed.empty() &&
        edit.start == previous.start + previous.inserted.size() &&
        previous.after.anchor == previous.after.cursor) {
      previous.inserted += edit.inserted;
      previous.after = edit.after;
      previous.time = edit.time;
      redo_.clear();
      return true;
    }
    if (recent && previous.inserted.empty() && edit.inserted.empty() &&
        edit.start + edit.removed.size() == previous.start &&
        previous.after.anchor == previous.after.cursor) {
      previous.removed.insert(0, edit.removed);
      previous.start = edit.start;
      previous.after = edit.after;
      previous.time = edit.time;
      redo_.clear();
      return true;
    }
  }
  try {
    undo_.push_back(std::move(edit));
    if (undo_.size() > 256) undo_.erase(undo_.begin());
    redo_.clear();
    return true;
  } catch (...) {
    return false;
  }
}

void Document::clear_history() {
  undo_.clear();
  redo_.clear();
}

bool Document::undo(Selection* selection) {
  if (undo_.empty()) return false;
  try {
    const Edit& previous = undo_.back();
    std::string updated_text = text_;
    updated_text.replace(previous.start, previous.inserted.size(),
                         previous.removed);
    redo_.reserve(redo_.size() + 1);
    Edit edit = std::move(undo_.back());
    undo_.pop_back();
    text_.swap(updated_text);
    selection_ = edit.before;
    if (selection != nullptr) *selection = selection_;
    redo_.push_back(std::move(edit));
    return true;
  } catch (...) {
    return false;
  }
}

bool Document::redo(Selection* selection) {
  if (redo_.empty()) return false;
  try {
    const Edit& previous = redo_.back();
    std::string updated_text = text_;
    updated_text.replace(previous.start, previous.removed.size(),
                         previous.inserted);
    undo_.reserve(undo_.size() + 1);
    Edit edit = std::move(redo_.back());
    redo_.pop_back();
    text_.swap(updated_text);
    selection_ = edit.after;
    if (selection != nullptr) *selection = selection_;
    undo_.push_back(std::move(edit));
    return true;
  } catch (...) {
    return false;
  }
}

bool Document::find_next(std::string_view needle, std::size_t from,
                         Match* match) const {
  if (needle.empty() || match == nullptr) return false;
  from = std::min(from, text_.size());
  std::size_t found = text_.find(needle, from);
  if (found == std::string::npos && from != 0) found = text_.find(needle, 0);
  if (found == std::string::npos) return false;
  match->start = found;
  match->end = found + needle.size();
  return true;
}

bool Document::line_start(std::size_t one_based_line,
                          std::size_t* byte_offset) const {
  if (one_based_line == 0 || byte_offset == nullptr) return false;
  std::size_t line = 1;
  std::size_t offset = 0;
  while (line < one_based_line) {
    const auto newline = text_.find('\n', offset);
    if (newline == std::string::npos) return false;
    offset = newline + 1;
    ++line;
  }
  *byte_offset = offset;
  return true;
}

void Document::line_column(std::size_t byte_offset,
                           std::size_t* one_based_line,
                           std::size_t* one_based_column) const {
  byte_offset = std::min(byte_offset, text_.size());
  byte_offset = previous_boundary(text_, byte_offset);
  std::size_t line = 1;
  std::size_t column = 1;
  for (std::size_t index = 0; index < byte_offset;) {
    const unsigned char value = static_cast<unsigned char>(text_[index]);
    if (value == '\n') {
      ++line;
      column = 1;
      ++index;
    } else {
      if (!is_continuation(value)) ++column;
      ++index;
    }
  }
  if (one_based_line != nullptr) *one_based_line = line;
  if (one_based_column != nullptr) *one_based_column = column;
}


}  // namespace plainroot::editor
