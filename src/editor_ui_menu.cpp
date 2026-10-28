#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>

#include <string_view>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

std::uint32_t length(const char* text) {
  return static_cast<std::uint32_t>(std::string_view(text).size());
}

}  // namespace

bool EditorUi::build_file_menu(std::string* error) {
  file_menu_ = plainroot_ui_menu_create_v1(context_, nullptr, 0.0F);
  file_menu_new_item_ = plainroot_ui_menu_item_create_v1(
      context_, _("New"), length(_("New")), 0.0F,
      file_menu_item_activated, this);
  file_menu_open_item_ = plainroot_ui_menu_item_create_v1(
      context_, _("Open"), length(_("Open")), 0.0F,
      file_menu_item_activated, this);
  file_menu_open_folder_item_ = plainroot_ui_menu_item_create_v1(
      context_, _("Open Folder"), length(_("Open Folder")), 0.0F,
      file_menu_item_activated, this);
  file_menu_reload_item_ = plainroot_ui_menu_item_create_v1(
      context_, _("Reload from Disk"), length(_("Reload from Disk")), 0.0F,
      file_menu_item_activated, this);
  auto* open_separator = plainroot_ui_menu_separator_create_v1(context_, 0.0F);
  file_menu_save_item_ = plainroot_ui_menu_item_create_v1(
      context_, _("Save"), length(_("Save")), 0.0F,
      file_menu_item_activated, this);
  file_menu_save_as_item_ = plainroot_ui_menu_item_create_v1(
      context_, _("Save As"), length(_("Save As")), 0.0F,
      file_menu_item_activated, this);
  auto* close_separator = plainroot_ui_menu_separator_create_v1(context_, 0.0F);
  file_menu_close_item_ = plainroot_ui_menu_item_create_v1(
      context_, _("Close"), length(_("Close")), 0.0F,
      file_menu_item_activated, this);
  auto* exit_separator = plainroot_ui_menu_separator_create_v1(context_, 0.0F);
  file_menu_exit_item_ = plainroot_ui_menu_item_create_v1(
      context_, _("Exit"), length(_("Exit")), 0.0F,
      file_menu_item_activated, this);

  if (file_menu_ == nullptr || file_menu_new_item_ == nullptr ||
      file_menu_open_item_ == nullptr ||
      file_menu_open_folder_item_ == nullptr ||
      file_menu_reload_item_ == nullptr ||
      open_separator == nullptr ||
      file_menu_save_item_ == nullptr || file_menu_save_as_item_ == nullptr ||
      close_separator == nullptr || file_menu_close_item_ == nullptr ||
      exit_separator == nullptr || file_menu_exit_item_ == nullptr) {
    if (error != nullptr) *error = _("Unable to create an editor control.");
    return false;
  }

  return append(file_menu_, file_menu_new_item_, error) &&
         append(file_menu_, file_menu_open_item_, error) &&
         append(file_menu_, file_menu_open_folder_item_, error) &&
         append(file_menu_, file_menu_reload_item_, error) &&
         append(file_menu_, open_separator, error) &&
         append(file_menu_, file_menu_save_item_, error) &&
         append(file_menu_, file_menu_save_as_item_, error) &&
         append(file_menu_, close_separator, error) &&
         append(file_menu_, file_menu_close_item_, error) &&
         append(file_menu_, exit_separator, error) &&
         append(file_menu_, file_menu_exit_item_, error);
}

void EditorUi::file_menu_action_activated(void* user_data,
                                          plainroot_ui_widget* action) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr) self->toggle_file_menu(action);
}

void EditorUi::file_menu_item_activated(void* user_data,
                                        plainroot_ui_widget* item) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr) self->activate_file_menu_item(item);
}

void EditorUi::toggle_file_menu(plainroot_ui_widget* action) {
  if (file_menu_ == nullptr || action == nullptr) return;
  std::uint32_t open = 0;
  if (plainroot_ui_menu_get_open_v1(file_menu_, &open) !=
      PLAINROOT_UI_RESULT_OK) {
    set_status(_("Unable to open the File menu."));
    return;
  }
  if (open != 0) {
    (void)plainroot_ui_menu_set_open_v1(file_menu_, 0);
    return;
  }
  if (plainroot_ui_menu_set_anchor_v1(file_menu_, action) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_menu_set_open_v1(file_menu_, 1) != PLAINROOT_UI_RESULT_OK)
    set_status(_("Unable to open the File menu."));
}

void EditorUi::activate_file_menu_item(plainroot_ui_widget* item) {
  if (item == file_menu_new_item_) {
    activate_file_action(FileAction::new_document);
  } else if (item == file_menu_open_item_) {
    activate_file_action(FileAction::open);
  } else if (item == file_menu_open_folder_item_) {
    activate_file_action(FileAction::open_folder);
  } else if (item == file_menu_reload_item_) {
    activate_file_action(FileAction::reload_from_disk);
  } else if (item == file_menu_save_item_) {
    activate_file_action(FileAction::save);
  } else if (item == file_menu_save_as_item_) {
    activate_file_action(FileAction::save_as);
  } else if (item == file_menu_close_item_) {
    activate_file_action(FileAction::close);
  } else if (item == file_menu_exit_item_) {
    activate_file_action(FileAction::exit);
  }
}

void EditorUi::activate_file_action(FileAction action) {
  if ((open_pending_ || folder_listing_pending_) &&
      action != FileAction::exit) {
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
  const bool keeping_recovery_draft =
      action == FileAction::new_document && !document_->has_path() &&
      !active_draft_id_.empty();
  if (document_->dirty() && action != FileAction::save &&
      action != FileAction::save_as && !keeping_recovery_draft) {
    begin_deferred_action(action);
    return;
  }
  perform_file_action(action);
}

void EditorUi::perform_file_action(FileAction action) {
  switch (action) {
    case FileAction::new_document:
      if (!document_->has_path() && !active_draft_id_.empty()) {
        if (!checkpoint_active_draft(false)) return;
        active_draft_id_.clear();
      }
      stop_file_watch();
      document_->new_document();
      pending_overwrite_path_.clear();
      external_change_detected_ = false;
      sync_text_area();
      update_active_draft(true);
      if (text_area_ != nullptr)
        (void)plainroot_ui_widget_accessibility_perform_action_v1(
            text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
      set_status(_("New document."));
      return;
    case FileAction::open:
      show_file_chooser(PLAINROOT_TOOLKIT_FILE_CHOOSER_OPEN_FILES);
      return;
    case FileAction::open_folder:
      show_file_chooser(PLAINROOT_TOOLKIT_FILE_CHOOSER_SELECT_FOLDER);
      return;
    case FileAction::reload_from_disk:
      if (!document_->has_path()) {
        set_status(_("This document has no associated file."));
        return;
      }
      submit_open_path(document_->path());
      return;
    case FileAction::save:
      save(false);
      return;
    case FileAction::save_as:
      save(true);
      return;
    case FileAction::close:
      stop_file_watch();
      document_->new_document();
      pending_overwrite_path_.clear();
      external_change_detected_ = false;
      sync_text_area();
      set_status(_("Document closed."));
      return;
    case FileAction::exit:
      if (window_ != nullptr)
        (void)plainroot_toolkit_window_request_close(window_);
      return;
    case FileAction::open_selected_path:
    case FileAction::open_recovery_draft:
      return;
    case FileAction::none:
      return;
  }
}

}  // namespace plainroot::editor
