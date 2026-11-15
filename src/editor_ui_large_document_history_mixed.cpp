#include "editor_ui.hpp"

namespace plainroot::editor {

prototype::RequestStatus EditorUi::queue_large_document_mixed_history_edit(
    OpenDocument &opened, prototype::LargeDocumentSession &session) {
  const auto &current = session.viewport_text();
  const auto selection = session.selection();
  if (selection.anchor != selection.cursor || selection.cursor > current.size())
    return prototype::RequestStatus::invalid_argument;

  const std::size_t cursor = selection.cursor;
  const std::uint32_t step = opened.profile_history_completed % 3;
  std::string next;
  try {
    next.assign(current);
  } catch (...) {
    return prototype::RequestStatus::out_of_memory;
  }

  if (step == 0) {
    const auto previous_newline =
        cursor == 0 ? std::string::npos : current.rfind('\n', cursor - 1);
    const auto line_begin =
        previous_newline == std::string::npos ? 0 : previous_newline + 1;
    const auto next_newline = current.find('\n', cursor);
    const auto line_end =
        next_newline == std::string::npos ? current.size() : next_newline;
    if (line_end < line_begin ||
        line_end - line_begin >=
            prototype::LargeDocumentSession::kMaximumEditableLineBytes)
      return prototype::RequestStatus::invalid_argument;
    try {
      next.insert(cursor, 1, 'x');
    } catch (...) {
      return prototype::RequestStatus::out_of_memory;
    }
    return session.replace_view(next, {cursor + 1, cursor + 1});
  }

  if (cursor == 0 || current[cursor - 1] != (step == 1 ? 'x' : 'y'))
    return prototype::RequestStatus::invalid_argument;
  if (step == 1) {
    next[cursor - 1] = 'y';
    return session.replace_view(next, {cursor, cursor});
  }

  next.erase(cursor - 1, 1);
  return session.replace_view(next, {cursor - 1, cursor - 1});
}

} // namespace plainroot::editor
