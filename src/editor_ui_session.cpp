#include "editor_ui.hpp"

#include <plainroot/core/log.hpp>
#include <plainroot/core/filesystem.hpp>

#include <filesystem>
#include <utility>

namespace plainroot::editor {
namespace {

std::string absolute_path(const std::string& path) {
  if (path.empty()) return {};
  std::error_code error;
  auto absolute = std::filesystem::absolute(path, error);
  return error ? path : absolute.lexically_normal().native();
}

}  // namespace

void EditorUi::persist_session_state() {
  if (!session_store_.available() || restoring_session_) return;

  SessionState state;
  try {
    state.folder_path = absolute_path(folder_path_);
    state.documents.reserve(open_documents_.size());
    for (const auto& opened : open_documents_) {
      SessionDocument item;
      if (opened->document.has_path()) {
        item.kind = SessionDocument::Kind::file;
        item.value = absolute_path(opened->document.path());
      } else if (!opened->draft_id.empty()) {
        item.kind = SessionDocument::Kind::draft;
        item.value = opened->draft_id;
      } else {
        continue;
      }
      if (item.value.empty()) continue;
      if (opened.get() == active_open_document_)
        state.active_index = state.documents.size();
      state.documents.push_back(std::move(item));
    }
  } catch (...) {
    (void)plainroot::core::logging::write(
        PLAINROOT_LOG_LEVEL_WARN, "session",
        "Unable to prepare the saved editor session state.");
    return;
  }

  std::string error;
  if (!session_store_.save(state, &error))
    (void)plainroot::core::logging::write(
        PLAINROOT_LOG_LEVEL_WARN, "session", error);
}

void EditorUi::restore_session() {
  if (!has_restored_session_) return;
  restoring_session_ = true;
  restore_has_opened_document_ = false;

  if (!restored_session_.folder_path.empty())
    start_folder_listing(restored_session_.folder_path);

  std::vector<PendingOpen> documents;
  try {
    documents.reserve(restored_session_.documents.size());
    for (const auto& saved : restored_session_.documents) {
      PendingOpen pending;
      pending.recovery_draft = saved.kind == SessionDocument::Kind::draft;
      pending.draft_id = pending.recovery_draft ? saved.value : std::string{};
      pending.path = pending.recovery_draft
                         ? draft_store_.path_for(saved.value)
                         : saved.value;
      if (!pending.path.empty()) documents.push_back(std::move(pending));
    }
    if (!documents.empty() &&
        restored_session_.active_index < restored_session_.documents.size()) {
      restore_active_document_ =
          restored_session_.documents[restored_session_.active_index];
    }
    for (std::size_t index = 1; index < documents.size(); ++index)
      queued_open_paths_.push_back(std::move(documents[index]));
  } catch (...) {
    queued_open_paths_.clear();
    restoring_session_ = false;
    restore_active_document_.reset();
    (void)plainroot::core::logging::write(
        PLAINROOT_LOG_LEVEL_WARN, "session",
        "Unable to restore the saved editor file list.");
    return;
  }

  has_restored_session_ = false;
  if (documents.empty()) {
    finish_session_restore();
  } else {
    auto first = std::move(documents.front());
    open_path_now(std::move(first.path), first.recovery_draft,
                  std::move(first.draft_id), true);
    open_next_queued_path();
  }
}

void EditorUi::finish_session_restore() {
  if (!restoring_session_ || open_pending_ || !queued_open_paths_.empty()) return;

  if (restore_active_document_.has_value()) {
    const auto& target = *restore_active_document_;
    OpenDocument* opened = nullptr;
    if (target.kind == SessionDocument::Kind::draft)
      opened = find_open_document_by_draft(target.value);
    else
      opened = find_open_document_by_path(target.value);
    if (opened != nullptr) (void)activate_open_document(opened->id);
  }

  restore_active_document_.reset();
  restoring_session_ = false;
  restore_has_opened_document_ = false;
  persist_session_state();
}

}  // namespace plainroot::editor
