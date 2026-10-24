#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>

#include <cstdio>
#include <cstring>
#include <string_view>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

std::uint32_t length(const char* text) {
  return static_cast<std::uint32_t>(std::string_view(text).size());
}

}  // namespace

void EditorUi::button_activated(void* user_data, plainroot_ui_widget* widget) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr) self->activate_button(widget);
}

void EditorUi::text_changed(void* user_data, plainroot_ui_widget* widget) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr || self->syncing_text_ || widget != self->text_area_ ||
      self->document_ == nullptr)
    return;
  const char* utf8 = nullptr;
  std::uint32_t utf8_length = 0;
  std::size_t anchor = 0;
  std::size_t cursor = 0;
  if (plainroot_ui_text_field_get_text_v1(widget, &utf8, &utf8_length) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_text_area_get_selection_v1(widget, &anchor, &cursor) !=
          PLAINROOT_UI_RESULT_OK ||
      !self->document_->accept_widget_edit(
          std::string_view(utf8, utf8_length), {anchor, cursor})) {
    self->set_status(_("The document change could not be recorded."));
    return;
  }
  self->update_title();
  self->update_status_position();
}

void EditorUi::activate_button(plainroot_ui_widget* widget) {
  if (widget == new_button_) {
    if (document_->dirty()) {
      set_status(_("Save or revert this document before creating another."));
      return;
    }
    document_->new_document();
    sync_text_area();
    set_status(_("New document."));
    return;
  }
  if (widget == open_button_) {
    if (document_->dirty()) {
      set_status(_("Save or revert this document before opening another."));
      return;
    }
    show_prompt(PromptKind::open);
    return;
  }
  if (widget == save_button_) {
    save(false);
    return;
  }
  if (widget == save_as_button_) {
    save(true);
    return;
  }
  if (widget == undo_button_) {
    Selection selection;
    if (document_->undo(&selection)) {
      document_->set_selection(selection);
      sync_text_area();
      set_status(_("Edit undone."));
    } else {
      set_status(_("Nothing to undo."));
    }
    return;
  }
  if (widget == redo_button_) {
    Selection selection;
    if (document_->redo(&selection)) {
      document_->set_selection(selection);
      sync_text_area();
      set_status(_("Edit redone."));
    } else {
      set_status(_("Nothing to redo."));
    }
    return;
  }
  if (widget == find_button_) {
    show_find_dialog();
    return;
  }
  if (widget == go_to_line_button_) {
    show_prompt(PromptKind::go_to_line);
    return;
  }
  if (widget == revert_button_) {
    if (!document_->dirty()) {
      set_status(_("The document has no unsaved changes."));
      return;
    }
    document_->revert();
    sync_text_area();
    set_status(_("Changes reverted."));
    return;
  }
  if (widget == prompt_accept_button_) {
    accept_prompt();
    return;
  }
  if (widget == prompt_cancel_button_ || widget == find_close_button_) {
    (void)plainroot_ui_context_dismiss_modal_v1(context_);
    return;
  }
  if (widget == find_next_button_) {
    find_next();
    return;
  }
  if (widget == replace_current_button_) {
    replace_current();
    return;
  }
  if (widget == replace_all_button_) replace_all();
}

void EditorUi::shortcut_activated(
    void* user_data, plainroot_toolkit_application*,
    plainroot_toolkit_window*, const char* action_id) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr) self->handle_shortcut(action_id);
}

void EditorUi::handle_shortcut(const char* action_id) {
  if (action_id == nullptr) return;
  const std::string_view action(action_id);
  if (action == "new") activate_button(new_button_);
  else if (action == "open") activate_button(open_button_);
  else if (action == "save") activate_button(save_button_);
  else if (action == "save-as") activate_button(save_as_button_);
  else if (action == "undo") activate_button(undo_button_);
  else if (action == "redo") activate_button(redo_button_);
  else if (action == "find") activate_button(find_button_);
  else if (action == "replace") show_find_dialog();
  else if (action == "go-to-line") activate_button(go_to_line_button_);
}

int EditorUi::close_requested(void* user_data,
                              plainroot_toolkit_window*) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr || self->document_ == nullptr ||
      !self->document_->dirty())
    return 1;
  self->set_status(_("Save or revert changes before closing."));
  return 0;
}

void EditorUi::set_status(const char* message) {
  if (status_label_ != nullptr && message != nullptr)
    (void)plainroot_ui_widget_set_text_v1(status_label_, message,
                                          length(message));
}

void EditorUi::update_title() {
  if (app_bar_ == nullptr || document_ == nullptr) return;
  std::string title = _("Plainroot Editor");
  title += " — ";
  title += document_->has_path() ? document_->path() : _("Untitled");
  if (document_->dirty()) title += " *";
  (void)plainroot_toolkit_app_bar_set_title_v1(
      app_bar_, title.c_str(), static_cast<std::uint32_t>(title.size()));
  const char* save_label = pending_overwrite_path_.empty()
                               ? _("Save")
                               : _("Overwrite");
  (void)plainroot_ui_widget_set_text_v1(
      save_button_, save_label, static_cast<std::uint32_t>(std::strlen(save_label)));
}

void EditorUi::update_status_position() {
  if (document_ == nullptr || status_label_ == nullptr) return;
  std::size_t line = 1;
  std::size_t column = 1;
  document_->line_column(document_->selection().cursor, &line, &column);
  char status[256]{};
  const char* format = document_->ascii_only()
                           ? _("Line %zu, column %zu · ASCII")
                           : _("Line %zu, column %zu · UTF-8");
  std::snprintf(status, sizeof(status), format, line, column);
  if (document_->dirty()) {
    const std::size_t used = std::strlen(status);
    if (used + 3 < sizeof(status)) std::snprintf(status + used,
                                                   sizeof(status) - used,
                                                   " · %s", _("Modified"));
  }
  set_status(status);
}

void EditorUi::sync_text_area() {
  if (text_area_ == nullptr || document_ == nullptr) return;
  syncing_text_ = true;
  const auto& text = document_->text();
  (void)plainroot_ui_widget_set_text_v1(
      text_area_, text.data(), static_cast<std::uint32_t>(text.size()));
  const auto selection = document_->selection();
  (void)plainroot_ui_text_area_set_selection_v1(
      text_area_, selection.anchor, selection.cursor);
  syncing_text_ = false;
  update_title();
  update_status_position();
}

void EditorUi::open_initial_path(const std::string& path) {
  if (!path.empty()) submit_open_path(path);
}

}  // namespace plainroot::editor
