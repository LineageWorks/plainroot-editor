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

bool EditorUi::build_edit_menu(std::string* error) {
  edit_menu_ = plainroot_ui_menu_create_v1(context_, nullptr, 0.0F);
  undo_button_ = plainroot_ui_menu_item_create_v1(
      context_, _("Undo"), length(_("Undo")), 0.0F,
      file_menu_item_activated, this);
  redo_button_ = plainroot_ui_menu_item_create_v1(
      context_, _("Redo"), length(_("Redo")), 0.0F,
      file_menu_item_activated, this);
  auto* history_separator =
      plainroot_ui_menu_separator_create_v1(context_, 0.0F);
  find_button_ = plainroot_ui_menu_item_create_v1(
      context_, _("Find and Replace"), length(_("Find and Replace")), 0.0F,
      file_menu_item_activated, this);
  go_to_line_button_ = plainroot_ui_menu_item_create_v1(
      context_, _("Go to Line"), length(_("Go to Line")), 0.0F,
      file_menu_item_activated, this);
  view_menu_item_ = plainroot_ui_menu_item_create_v1(
      context_, _("View"), length(_("View")), 0.0F, nullptr, nullptr);
  auto* navigation_separator =
      plainroot_ui_menu_separator_create_v1(context_, 0.0F);
  revert_button_ = plainroot_ui_menu_item_create_v1(
      context_, _("Revert"), length(_("Revert")), 0.0F,
      file_menu_item_activated, this);

  if (edit_menu_ == nullptr || undo_button_ == nullptr ||
      redo_button_ == nullptr || history_separator == nullptr ||
      find_button_ == nullptr || go_to_line_button_ == nullptr ||
      view_menu_item_ == nullptr ||
      navigation_separator == nullptr || revert_button_ == nullptr) {
    if (error != nullptr) *error = _("Unable to create an editor control.");
    return false;
  }

  return append(edit_menu_, undo_button_, error) &&
         append(edit_menu_, redo_button_, error) &&
         append(edit_menu_, history_separator, error) &&
         append(edit_menu_, find_button_, error) &&
         append(edit_menu_, go_to_line_button_, error) &&
         append(edit_menu_, view_menu_item_, error) &&
         append(edit_menu_, navigation_separator, error) &&
         append(edit_menu_, revert_button_, error);
}

bool EditorUi::build_view_menu(std::string* error) {
  view_menu_ = plainroot_ui_menu_create_v1(context_, nullptr, 0.0F);
  view_menu_hide_line_numbers_item_ = plainroot_ui_menu_radio_item_create_v1(
      context_, _("Hide Line Numbers"), length(_("Hide Line Numbers")), 1,
      0.0F, file_menu_item_activated, this);
  view_menu_show_line_numbers_item_ = plainroot_ui_menu_radio_item_create_v1(
      context_, _("Show Line Numbers"), length(_("Show Line Numbers")), 0,
      0.0F, file_menu_item_activated, this);
  const char* wrap_column = _("Wrap column");
  view_menu_wrap_column_item_ = plainroot_ui_menu_item_create_v1(
      context_, wrap_column, length(wrap_column), 0.0F, file_menu_item_activated, this);
  const char* focus_mode = _("Focus mode");
  view_menu_focus_item_ = plainroot_ui_menu_check_item_create_v1(
      context_, focus_mode, length(focus_mode), 0, 0.0F,
      file_menu_item_activated, this);
  const char* highlight = _("Syntax highlighting");
  view_menu_highlight_item_ = plainroot_ui_menu_check_item_create_v1(
      context_, highlight, length(highlight), 0, 0.0F, file_menu_item_activated, this);
  const char* markdown = _("Markdown preview");
  view_menu_markdown_item_ = plainroot_ui_menu_item_create_v1(
      context_, markdown, length(markdown), 0.0F, file_menu_item_activated, this);
  if (view_menu_ == nullptr || view_menu_hide_line_numbers_item_ == nullptr ||
      view_menu_show_line_numbers_item_ == nullptr) {
    if (error != nullptr) *error = _("Unable to create an editor control.");
    return false;
  }
  if (!append(view_menu_, view_menu_hide_line_numbers_item_, error) ||
      !append(view_menu_, view_menu_show_line_numbers_item_, error) ||
      !append(view_menu_, view_menu_wrap_column_item_, error) ||
      !append(view_menu_, view_menu_focus_item_, error) ||
      !append(view_menu_, view_menu_highlight_item_, error) ||
      !append(view_menu_, view_menu_markdown_item_, error))
    return false;
  if (plainroot_ui_menu_item_set_submenu_v1(view_menu_item_, view_menu_) !=
      PLAINROOT_UI_RESULT_OK) {
    if (error != nullptr)
      *error = _("Unable to assemble the editor interface.");
    return false;
  }
  return true;
}

void EditorUi::file_menu_action_activated(void* user_data,
                                          plainroot_ui_widget* action) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr)
    self->toggle_menu(self->file_menu_, action,
                      _("Unable to open the File menu."));
}

void EditorUi::edit_menu_action_activated(void* user_data,
                                          plainroot_ui_widget* action) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr)
    self->toggle_menu(self->edit_menu_, action,
                      _("Unable to open the Edit menu."));
}

void EditorUi::file_menu_item_activated(void* user_data,
                                        plainroot_ui_widget* item) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr) self->activate_file_menu_item(item);
}

void EditorUi::toggle_menu(plainroot_ui_widget* menu,
                           plainroot_ui_widget* action,
                           const char* error_message) {
  if (menu == nullptr || action == nullptr) return;
  std::uint32_t open = 0;
  if (plainroot_ui_menu_get_open_v1(menu, &open) !=
      PLAINROOT_UI_RESULT_OK) {
    set_status(error_message);
    return;
  }
  if (open != 0) {
    (void)plainroot_ui_menu_set_open_v1(menu, 0);
    return;
  }
  if (plainroot_ui_menu_set_anchor_v1(menu, action) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_menu_set_open_v1(menu, 1) != PLAINROOT_UI_RESULT_OK)
    set_status(error_message);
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
  } else if (item == view_menu_focus_item_) {
    focus_mode_ = !focus_mode_;
    update_sidebar_visibility();
  } else if (item == view_menu_highlight_item_) {
    highlight_enabled_ = !highlight_enabled_;
    if (highlight_enabled_) schedule_highlight();
    else {
      cancel_highlight();
      (void)plainroot_ui_text_area_set_color_ranges_v1(text_area_, nullptr, 0);
    }
  } else if (item == view_menu_markdown_item_) {
    show_markdown_preview();
  } else if (item == view_menu_wrap_column_item_) {
    show_value_prompt(true);
  } else if (item == view_menu_show_line_numbers_item_ ||
             item == view_menu_hide_line_numbers_item_) {
    const bool show = item == view_menu_show_line_numbers_item_;
    const auto result = plainroot_ui_text_area_set_line_numbers_v1(
        text_area_, show ? 1U : 0U);
    if (result != PLAINROOT_UI_RESULT_OK) {
      set_status(_("Unable to change line number display."));
      std::uint32_t enabled = 0;
      if (plainroot_ui_text_area_get_line_numbers_v1(text_area_, &enabled) ==
          PLAINROOT_UI_RESULT_OK) {
        (void)plainroot_ui_menu_radio_item_set_selected_v1(
            view_menu_show_line_numbers_item_, enabled);
        (void)plainroot_ui_menu_radio_item_set_selected_v1(
            view_menu_hide_line_numbers_item_, enabled == 0 ? 1U : 0U);
      }
    }
  } else if (item == undo_button_ || item == redo_button_ ||
             item == find_button_ || item == go_to_line_button_ ||
             item == revert_button_) {
    activate_button(item);
  }
}

void EditorUi::activate_file_action(FileAction action) {
  if (current_large_document_busy()) {
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
  if (open_pending_ && action != FileAction::exit) {
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
  if (action == FileAction::close) {
    if (active_open_document_ != nullptr)
      request_close_open_document(active_open_document_->id);
    return;
  }
  if (document_ == nullptr && action != FileAction::new_document &&
      action != FileAction::open && action != FileAction::open_folder &&
      action != FileAction::exit) {
    set_status(_("No file is open."));
    return;
  }
  if (action == FileAction::reload_from_disk && current_document_dirty()) {
    begin_deferred_action(action);
    return;
  }
  perform_file_action(action);
}

void EditorUi::perform_file_action(FileAction action) {
  switch (action) {
    case FileAction::new_document:
      if (create_open_document()) set_status(_("New document."));
      return;
    case FileAction::open:
      show_file_chooser(PLAINROOT_TOOLKIT_FILE_CHOOSER_OPEN_FILES);
      return;
    case FileAction::open_folder:
      show_file_chooser(PLAINROOT_TOOLKIT_FILE_CHOOSER_SELECT_FOLDER);
      return;
    case FileAction::reload_from_disk:
      if (document_ == nullptr) {
        set_status(_("No file is open."));
        return;
      }
      if (!document_->has_path()) {
        set_status(_("This document has no associated file."));
        return;
      }
      open_path_now(document_->path(), false, {}, true);
      return;
    case FileAction::save:
      save(false);
      return;
    case FileAction::save_as:
      save(true);
      return;
    case FileAction::close:
      if (active_open_document_ != nullptr)
        request_close_open_document(active_open_document_->id);
      return;
    case FileAction::exit:
      if (window_ != nullptr && close_requested(this, window_))
        (void)plainroot_toolkit_window_request_close(window_);
      return;
    case FileAction::close_open_document:
      return;
    case FileAction::none:
      return;
  }
}

}  // namespace plainroot::editor
