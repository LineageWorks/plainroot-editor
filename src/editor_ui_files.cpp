#include "editor_ui.hpp"
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
#include "large_document_profile.hpp"
#endif

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/theme.h>

#include <cerrno>
#include <charconv>
#include <cstring>
#include <string_view>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

std::uint32_t length(const char* text) {
  return static_cast<std::uint32_t>(std::string_view(text).size());
}

bool is_unavailable_storage_error(std::int32_t native_error) {
  switch (native_error) {
    case EIO:
    case ENODEV:
    case ENXIO:
    case ENOTCONN:
    case ESTALE:
    case ENETDOWN:
    case ENETUNREACH:
    case EHOSTDOWN:
    case EHOSTUNREACH:
    case ETIMEDOUT:
    case ECONNRESET:
      return true;
    default:
      return false;
  }
}

}  // namespace

bool EditorUi::build_prompt_dialog(std::string* error) {
  prompt_dialog_ = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 16.0F, 1.0F);
  prompt_title_ = plainroot_ui_label_create_v1(
      context_, _("Go to Line"), length(_("Go to Line")),
      PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0.0F);
  prompt_field_ = plainroot_ui_text_field_create_v1(
      context_, "", 0, nullptr, 0, 4096, 1.0F,
      nullptr, nullptr);
  auto* buttons = plainroot_ui_wrap_create_v1(context_, 8.0F, 8.0F, 0.0F);
  prompt_accept_button_ = plainroot_ui_button_create_v1(
      context_, _("Go"), length(_("Go")), 0.0F,
      button_activated, this);
  prompt_cancel_button_ = plainroot_ui_button_create_v1(
      context_, _("Cancel"), length(_("Cancel")), 0.0F,
      button_activated, this);
  if (prompt_dialog_ == nullptr || prompt_title_ == nullptr ||
      prompt_field_ == nullptr || buttons == nullptr ||
      prompt_accept_button_ == nullptr || prompt_cancel_button_ == nullptr ||
      !append(prompt_dialog_, prompt_title_, error) ||
      !append(prompt_dialog_, prompt_field_, error) ||
      !append(prompt_dialog_, buttons, error) ||
      !append(buttons, prompt_accept_button_, error) ||
      !append(buttons, prompt_cancel_button_, error))
    return false;
  if (plainroot_ui_widget_set_accessible_name_v1(
          prompt_field_, _("Line number"), length(_("Line number"))) !=
      PLAINROOT_UI_RESULT_OK) {
    if (error != nullptr) *error = _("Unable to create the file prompt.");
    return false;
  }
  (void)plainroot_ui_button_set_style_v1(
      prompt_cancel_button_, PLAINROOT_UI_BUTTON_STYLE_FLAT);
  (void)plainroot_ui_text_field_set_submit_callback_v1(prompt_field_,
      [](void* data, plainroot_ui_widget*) { static_cast<EditorUi*>(data)->accept_prompt(); },
      this);
  return true;
}

void EditorUi::show_go_to_line_prompt() {
  show_value_prompt(false);
}

void EditorUi::show_value_prompt(bool wrap_column) {
  if (text_area_ == nullptr || (!wrap_column && document_ == nullptr)) {
    set_status(_("No file is open."));
    return;
  }
  prompt_sets_wrap_column_ = wrap_column;
  const char* title = wrap_column ? _("Wrap column (0 uses the editor width)") : _("Go to Line");
  const char* action = wrap_column ? _("Apply") : _("Go");
  const char* name = wrap_column ? _("Wrap column") : _("Line number");
  uint32_t column = 0;
  (void)plainroot_ui_text_area_get_wrap_column_v1(text_area_, &column);
  const auto initial = wrap_column ? std::to_string(column) : std::string{};
  (void)plainroot_ui_widget_set_text_v1(
      prompt_title_, title, static_cast<std::uint32_t>(std::strlen(title)));
  (void)plainroot_ui_widget_set_accessible_name_v1(
      prompt_field_, name, length(name));
  (void)plainroot_ui_widget_set_text_v1(
      prompt_field_, initial.data(), static_cast<uint32_t>(initial.size()));
  (void)plainroot_ui_widget_set_text_v1(
      prompt_accept_button_, action,
      static_cast<std::uint32_t>(std::strlen(action)));
  plainroot_ui_modal_options_v1 options{};
  options.struct_size = sizeof(options);
  options.dismiss_on_escape = 1;
  options.dismiss_on_backdrop = 1;
  options.width = 480.0F;
  if (plainroot_ui_context_show_modal_v1(
          context_, prompt_dialog_, &options, nullptr, nullptr) !=
      PLAINROOT_UI_RESULT_OK) {
    set_status(_("Unable to open the requested prompt."));
  }
}

void EditorUi::accept_prompt() {
  if (text_area_ == nullptr || (!prompt_sets_wrap_column_ && document_ == nullptr)) {
    set_status(_("No file is open."));
    return;
  }
  const char* utf8 = nullptr;
  std::uint32_t utf8_length = 0;
  if (plainroot_ui_text_field_get_text_v1(
          prompt_field_, &utf8, &utf8_length) != PLAINROOT_UI_RESULT_OK) {
    set_status(_("Unable to read the prompt value."));
    return;
  }
  const std::string value(utf8, utf8_length);
  (void)plainroot_ui_context_dismiss_modal_v1(context_);
  std::size_t requested_line = 0;
  const auto [end, parse_error] = std::from_chars(
      value.data(), value.data() + value.size(), requested_line);
  if (prompt_sets_wrap_column_) {
    if (parse_error != std::errc{} || end != value.data() + value.size() ||
        requested_line > 1000) {
      set_status(_("Enter a wrap column from 0 to 1000."));
    } else {
      const auto column = static_cast<uint32_t>(requested_line);
      (void)plainroot_ui_text_area_set_wrap_column_v1(text_area_, column);
      if (!session_store_.save_wrap_column(column))
        set_status(_("Unable to save the wrap column."));
    }
    return;
  }
  if (parse_error != std::errc{} || end != value.data() + value.size() ||
      requested_line == 0) {
    set_status(_("Enter a positive line number."));
    return;
  }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (auto *large = active_large_document(); large != nullptr) {
    std::size_t anchor = 0;
    std::size_t cursor = 0;
    std::uint32_t anchor_affinity = prototype::kCaretAffinityLeading;
    std::uint32_t cursor_affinity = prototype::kCaretAffinityLeading;
    if (plainroot_ui_text_area_get_selection_v2(
            text_area_, &anchor, &cursor, &anchor_affinity, &cursor_affinity) ==
        PLAINROOT_UI_RESULT_OK)
      large->set_selection({anchor, cursor}, anchor_affinity, cursor_affinity);
    if (large->navigate_to_line(requested_line) !=
        prototype::RequestStatus::queued) {
      set_status(_("That line is outside the document."));
      return;
    }
    active_open_document_->large_document_restore_focus_after_navigation =
        true;
    sync_large_document_text_area(false);
    set_status(_("Moved to the requested line."));
    return;
  }
#endif
  std::size_t offset = 0;
  if (!document_->line_start(requested_line, &offset)) {
    set_status(_("That line is outside the document."));
    return;
  }
  const Selection selection{offset, offset};
  document_->set_selection(selection);
  (void)plainroot_ui_text_area_set_selection_v1(
      text_area_, selection.anchor, selection.cursor);
  (void)plainroot_ui_widget_accessibility_perform_action_v1(
      text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
  update_status_position();
  set_status(_("Moved to the requested line."));
}

void EditorUi::save(bool save_as) {
  if (document_ == nullptr || active_open_document_ == nullptr) {
    set_status(_("No file is open."));
    return;
  }
  if (save_as) {
    show_file_chooser(PLAINROOT_TOOLKIT_FILE_CHOOSER_SAVE_FILE);
    return;
  }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (current_document_is_large()) {
    if (!active_open_document_->pending_overwrite_path.empty()) {
      save_large_document_to(
          active_open_document_->pending_overwrite_path, true);
    } else if (document_->has_path()) {
      save_large_document_to(document_->path(), false);
    } else {
      show_file_chooser(PLAINROOT_TOOLKIT_FILE_CHOOSER_SAVE_FILE);
    }
    return;
  }
#endif
  if (!active_open_document_->pending_overwrite_path.empty()) {
    const std::string path = active_open_document_->pending_overwrite_path;
    save_to(path, true);
    return;
  }
  if (!document_->has_path()) {
    show_file_chooser(PLAINROOT_TOOLKIT_FILE_CHOOSER_SAVE_FILE);
    return;
  }
  save_to(document_->path(), false);
}

void EditorUi::submit_open_path(std::string path, bool replace_active) {
  if (current_large_document_busy()) {
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
  if (path.empty()) {
    set_status(_("Enter a file path."));
    return;
  }
  if (open_pending_) {
    try {
      PendingOpen pending;
      pending.path = std::move(path);
      queued_open_paths_.push_back(std::move(pending));
      if (restoring_session_) restore_active_document_.reset();
      set_status(_("Please wait for the current file operation to finish."));
    } catch (...) {
      set_status(_("Unable to open another document."));
    }
    return;
  }
  if (auto* existing = find_open_document_by_path(path); existing != nullptr) {
    (void)activate_open_document(existing->id);
    return;
  }
  if (!replace_active && document_ != nullptr && !document_->has_path() &&
      active_open_document_ != nullptr &&
      !active_open_document_->draft_id.empty() &&
      !checkpoint_active_draft(true))
    return;
  open_path_now(std::move(path), false, {}, replace_active);
}

void EditorUi::submit_open_paths(std::vector<std::string> paths) {
  if (current_large_document_busy()) {
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
  if (!detail::assign_open_paths(queued_open_paths_, std::move(paths),
                                 open_pending_)) {
    set_status(_("Unable to open another document."));
    return;
  }
  if (open_pending_) {
    if (restoring_session_) restore_active_document_.reset();
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
  open_next_queued_path();
}

void EditorUi::open_next_queued_path() {
  while (!open_pending_ && !queued_open_paths_.empty()) {
    PendingOpen pending = std::move(queued_open_paths_.front());
    queued_open_paths_.pop_front();
    auto* existing = pending.recovery_draft
                         ? find_open_document_by_draft(pending.draft_id)
                         : find_open_document_by_path(pending.path);
    if (existing != nullptr) {
      if (!activate_open_document(existing->id)) {
        queued_open_paths_.clear();
        finish_session_restore();
        return;
      }
      continue;
    }
    if (document_ != nullptr && !document_->has_path() &&
        active_open_document_ != nullptr &&
        !active_open_document_->draft_id.empty() &&
        !checkpoint_active_draft(true)) {
      queued_open_paths_.clear();
      finish_session_restore();
      return;
    }
    open_path_now(std::move(pending.path), pending.recovery_draft,
                  std::move(pending.draft_id),
                  restoring_session_ && !restore_has_opened_document_);
  }
  finish_session_restore();
}

void EditorUi::open_path_now(std::string path, bool recovery_draft,
                             std::string draft_id, bool replace_active) {
  if (open_pending_) return;
  if (path.empty()) {
    set_status(_("Enter a file path."));
    return;
  }
  if (recovery_draft) {
    if (auto* existing = find_open_document_by_draft(draft_id);
        existing != nullptr) {
      (void)activate_open_document(existing->id);
      return;
    }
  } else if (auto* existing = find_open_document_by_path(path);
             existing != nullptr &&
             !(replace_active && existing == active_open_document_)) {
    (void)activate_open_document(existing->id);
    return;
  }
  pending_open_path_ = std::move(path);
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  profile_pending_large_open_started_at_.reset();
  profile_pending_large_open_started_monotonic_ns_ = 0;
  if (!recovery_draft && prototype::large_document_profile_enabled())
    profile_pending_large_open_started_at_ =
        prototype::LargeDocumentProfileClock::now();
  if (profile_pending_large_open_started_at_.has_value())
    profile_pending_large_open_started_monotonic_ns_ =
        prototype::large_document_profile_monotonic_ns();
#endif
  pending_open_is_draft_ = recovery_draft;
  pending_open_draft_id_ = recovery_draft ? std::move(draft_id) : std::string{};
  pending_open_replaces_active_ = replace_active;
  open_pending_ = true;
  update_sidebar_selection();
  const bool has_active_document = active_open_document_ != nullptr;
  if (has_active_document && text_area_ != nullptr)
    (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
  // Keep the welcome view stable while the first file is classified. Large
  // documents can show their initial viewport without first drawing an empty
  // document state; smaller files display this status once stat completes.
  if (has_active_document) set_status(_("Loading file…"));
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (!recovery_draft && prototype::large_document_path_enabled()) {
    const auto result = filesystem_executor_.stat(
        pending_open_path_, open_request_, true,
        [this](plainroot::core::filesystem::AsyncRequest& request,
               plainroot_core_fs_result_v1 completion_result,
               std::int32_t native_error) {
          complete_open_stat(request, completion_result, native_error);
        });
    if (result != PLAINROOT_CORE_FS_OK) {
      open_pending_ = false;
      pending_open_path_.clear();
      pending_open_is_draft_ = false;
      pending_open_draft_id_.clear();
      pending_open_replaces_active_ = false;
      profile_pending_large_open_started_at_.reset();
      profile_pending_large_open_started_monotonic_ns_ = 0;
      update_sidebar_selection();
      if (text_area_ != nullptr)
        (void)plainroot_ui_widget_set_enabled_v1(
            text_area_, document_ != nullptr ? 1 : 0);
      report_file_error(result, "open", 0);
      open_next_queued_path();
    }
    return;
  }
#endif
  submit_open_read();
}

bool EditorUi::save_to(std::string path, bool overwrite_external) {
  if (document_ == nullptr || active_open_document_ == nullptr) {
    set_status(_("No file is open."));
    return false;
  }
  if (path.empty()) {
    set_status(_("Enter a file path."));
    return false;
  }
  if (auto* existing = find_open_document_by_path(path);
      existing != nullptr && existing != active_open_document_) {
    set_status(_("That file is already open."));
    return false;
  }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (current_document_is_large())
    return save_large_document_to(std::move(path), overwrite_external);
#endif
  stop_file_watch();
  std::int32_t native_error = 0;
  const auto result = document_->save(path, overwrite_external, &native_error);
  if (result == PLAINROOT_CORE_FS_BUSY && !overwrite_external) {
    active_open_document_->external_change_detected = true;
    start_file_watch(document_->path());
    active_open_document_->pending_overwrite_path = std::move(path);
    update_title();
    set_status(_("File changed on disk. Press Overwrite to replace it."));
    return false;
  }
  if (result == PLAINROOT_CORE_FS_COMMITTED_NOT_DURABLE) {
    active_open_document_->external_change_detected = false;
    start_file_watch(document_->path());
    active_open_document_->pending_overwrite_path.clear();
    update_title();
    set_status(_("File was saved, but disk durability could not be confirmed."));
    return false;
  }
  if (result != PLAINROOT_CORE_FS_OK) {
    start_file_watch(document_->path());
    report_file_error(result, "save", native_error);
    return false;
  }
  active_open_document_->pending_overwrite_path.clear();
  active_open_document_->external_change_detected = false;
  discard_active_draft();
  start_file_watch(document_->path());
  update_title();
  update_sidebar_selection();
  refresh_open_documents();
  persist_session_state();
  set_status(_("File saved."));
  return true;
}

void EditorUi::report_file_error(plainroot_core_fs_result_v1 result,
                                 const char* operation,
                                 std::int32_t native_error) {
  const bool opening = std::string_view(operation) == "open";
  if (result == PLAINROOT_CORE_FS_READ_ONLY) {
    set_status(
        _("This storage location is read-only. Changes were not saved."));
    return;
  }
  if (result == PLAINROOT_CORE_FS_BUSY || native_error == EBUSY) {
    set_status(opening
                   ? _("The storage location is busy. Try again.")
                   : _("The storage location is busy. Your changes were not "
                       "saved; try again."));
    return;
  }
  if (is_unavailable_storage_error(native_error)) {
    set_status(opening
                   ? _("The storage device or network location is unavailable.")
                   : _("The storage device or network location is unavailable. "
                       "Your changes remain unsaved."));
    return;
  }
  switch (result) {
    case PLAINROOT_CORE_FS_NOT_FOUND:
      set_status(_("File not found."));
      break;
    case PLAINROOT_CORE_FS_PERMISSION_DENIED:
      set_status(_("Permission denied while accessing the file."));
      break;
    case PLAINROOT_CORE_FS_INVALID_UTF8:
      set_status(_("This file is not valid UTF-8 text."));
      break;
    case PLAINROOT_CORE_FS_TOO_LARGE:
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
      if (opening && prototype::large_document_path_enabled() &&
          !prototype::large_document_open_limit_override_enabled()) {
        set_status(_("The default file size limit is 256 MiB."));
        break;
      }
#endif
      set_status(_("Files larger than 64 MiB are not supported yet."));
      break;
    case PLAINROOT_CORE_FS_INVALID_ARGUMENT:
      set_status(_("This file contains unsupported binary data."));
      break;
    case PLAINROOT_CORE_FS_IS_DIRECTORY:
      set_status(_("A directory cannot be opened as a text document."));
      break;
    case PLAINROOT_CORE_FS_SYMLINK_REJECTED:
      set_status(_("Saving through a symbolic link is not supported."));
      break;
    default:
      set_status(opening ? _("Unable to open this file.")
                         : _("Unable to save this file."));
      break;
  }
}

}  // namespace plainroot::editor
