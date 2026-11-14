#include "editor_ui.hpp"
#include "editor_ui_paths.hpp"

#include <plainroot/core/log.hpp>

#include <utility>

namespace plainroot::editor {
namespace {

std::string absolute_path(const std::string& path) {
  if (path.empty()) return {};
  const auto absolute = detail::absolute_path(path);
  return absolute.has_value() ? *absolute : path;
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
  std::string contents;
  if (!session_store_.encode(state, &contents, &error)) {
    (void)plainroot::core::logging::write(
        PLAINROOT_LOG_LEVEL_WARN, "session", error);
    return;
  }
  if (contents != latest_session_snapshot_)
    latest_session_snapshot_ = std::move(contents);
  if (!session_save_in_flight_ &&
      latest_session_snapshot_ != persisted_session_snapshot_)
    (void)submit_session_state_snapshot();
}

bool EditorUi::submit_session_state_snapshot() {
  if (!session_store_.available() || session_save_in_flight_ ||
      latest_session_snapshot_.empty())
    return false;

  in_flight_session_snapshot_ = latest_session_snapshot_;
  plainroot::core::filesystem::WriteOptions options;
  options.flags = PLAINROOT_CORE_FS_WRITE_DURABLE;
  options.file_mode = 0600;
  const auto result = filesystem_executor_.write_utf8(
      session_store_.path(), in_flight_session_snapshot_,
      session_save_request_, options,
      [this](plainroot::core::filesystem::AsyncRequest& request,
             plainroot_core_fs_result_v1 completion_result,
             std::int32_t native_error) {
        complete_session_state_write(request, completion_result,
                                     native_error);
      });
  if (result != PLAINROOT_CORE_FS_OK) {
    session_save_request_ = {};
    in_flight_session_snapshot_.clear();
    std::string message = "Unable to queue the saved editor session (result ";
    message.append(std::to_string(static_cast<int>(result)));
    message.push_back(')');
    (void)plainroot::core::logging::write(
        PLAINROOT_LOG_LEVEL_WARN, "session", message);
    return false;
  }
  session_save_in_flight_ = true;
  return true;
}

void EditorUi::complete_session_state_write(
    plainroot::core::filesystem::AsyncRequest& request,
    plainroot_core_fs_result_v1 result, std::int32_t native_error) {
  (void)request;
  const std::string completed_snapshot =
      std::move(in_flight_session_snapshot_);
  session_save_request_ = {};
  session_save_in_flight_ = false;

  if (result == PLAINROOT_CORE_FS_OK) {
    persisted_session_snapshot_ = completed_snapshot;
  } else {
    std::string message = "Unable to save the editor session (result ";
    message.append(std::to_string(static_cast<int>(result)));
    message.append(", native error ");
    message.append(std::to_string(native_error));
    message.push_back(')');
    (void)plainroot::core::logging::write(
        PLAINROOT_LOG_LEVEL_WARN, "session", message);
  }

  const bool newer_snapshot = latest_session_snapshot_ != completed_snapshot;
  const bool save_latest =
      newer_snapshot && latest_session_snapshot_ != persisted_session_snapshot_;
  if (save_latest) (void)submit_session_state_snapshot();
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
