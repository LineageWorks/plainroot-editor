#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>

#include <string_view>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

std::uint32_t length(const char* text) {
  return static_cast<std::uint32_t>(std::string_view(text).size());
}

} // namespace

bool EditorUi::build_unsaved_dialog(std::string* error) {
  unsaved_dialog_ = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 16.0F, 1.0F);
  auto* title = plainroot_ui_label_create_v1(
      context_, _("Unsaved changes"), length(_("Unsaved changes")),
      PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0.0F);
  auto* message = plainroot_ui_label_create_v1(
      context_, _("Save changes to this document before continuing?"),
      length(_("Save changes to this document before continuing?")),
      PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 1.0F);
  auto* actions = plainroot_ui_wrap_create_v1(context_, 8.0F, 8.0F, 0.0F);
  auto* alignment = plainroot_ui_alignment_create_v1(
      context_, PLAINROOT_UI_ALIGN_END, PLAINROOT_UI_ALIGN_CENTER, 0.0F);
  unsaved_cancel_button_ = plainroot_ui_button_create_v1(
      context_, _("Cancel"), length(_("Cancel")), 0.0F, button_activated, this);
  unsaved_discard_button_ = plainroot_ui_button_create_v1(
      context_, _("Discard"), length(_("Discard")), 0.0F, button_activated,
      this);
  unsaved_save_button_ = plainroot_ui_button_create_v1(
      context_, _("Save"), length(_("Save")), 0.0F, button_activated, this);

  if (unsaved_dialog_ == nullptr || title == nullptr || message == nullptr ||
      actions == nullptr || alignment == nullptr ||
      unsaved_cancel_button_ == nullptr || unsaved_discard_button_ == nullptr ||
      unsaved_save_button_ == nullptr ||
      !append(unsaved_dialog_, title, error) ||
      !append(unsaved_dialog_, message, error) ||
      !append(unsaved_dialog_, alignment, error) ||
      !append(alignment, actions, error) ||
      !append(actions, unsaved_cancel_button_, error) ||
      !append(actions, unsaved_discard_button_, error) ||
      !append(actions, unsaved_save_button_, error))
    return false;

  if (plainroot_ui_widget_set_text_direction_v1(
          unsaved_dialog_, text_direction_) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_accessible_name_v1(
          unsaved_dialog_, _("Unsaved changes"),
          length(_("Unsaved changes"))) != PLAINROOT_UI_RESULT_OK) {
    if (error != nullptr)
      *error = _("Unable to create the save decision dialog.");
    return false;
  }
  (void)plainroot_ui_button_set_style_v1(unsaved_cancel_button_,
                                         PLAINROOT_UI_BUTTON_STYLE_TEXT);
  (void)plainroot_ui_button_set_style_v1(unsaved_discard_button_,
                                         PLAINROOT_UI_BUTTON_STYLE_TEXT);
  (void)plainroot_ui_button_set_style_v1(unsaved_save_button_,
                                         PLAINROOT_UI_BUTTON_STYLE_FILLED);
  return true;
}

void EditorUi::unsaved_dialog_dismissed(void* user_data, std::uint32_t reason) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr)
    self->finish_unsaved_dialog(reason);
}

void EditorUi::begin_deferred_action(FileAction action) {
  if (action == FileAction::none)
    return;
  const bool untitled_has_content =
      action == FileAction::close_open_document && !document_->has_path() &&
      current_document_has_content();
  if (!current_document_dirty() && !untitled_has_content) {
    if (action == FileAction::close_open_document) {
      const auto id = deferred_open_document_id_;
      deferred_open_document_id_ = 0;
      close_open_document(id);
    }
    else
      perform_file_action(action);
    return;
  }
  if (deferred_action_ != FileAction::none)
    return;

  // The compact file browser occupies the same modal slot as this decision.
  dismiss_file_navigation(true);
  deferred_action_ = action;
  unsaved_choice_ = UnsavedChoice::none;
  const char* save_label = active_open_document_->pending_overwrite_path.empty()
                               ? _("Save")
                               : _("Overwrite");
  (void)plainroot_ui_widget_set_text_v1(unsaved_save_button_, save_label,
                                        length(save_label));
  (void)plainroot_ui_widget_set_accessible_name_v1(
      unsaved_save_button_, save_label, length(save_label));

  plainroot_ui_modal_options_v1 options{};
  options.struct_size = sizeof(options);
  options.dismiss_on_escape = 1;
  options.dismiss_on_backdrop = 1;
  options.width = 560.0F;
  if (plainroot_ui_context_show_modal_v1(context_, unsaved_dialog_, &options,
                                         unsaved_dialog_dismissed,
                                         this) != PLAINROOT_UI_RESULT_OK) {
    clear_deferred_action();
    set_status(_("Unable to open the save decision dialog."));
  }
}

void EditorUi::finish_unsaved_dialog(std::uint32_t reason) {
  (void)reason;
  const auto choice = unsaved_choice_;
  unsaved_choice_ = UnsavedChoice::none;
  if (deferred_action_ == FileAction::none)
    return;

  if (choice == UnsavedChoice::discard) {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    if (current_document_is_large()) {
      auto *large = active_large_document();
      if (large != nullptr &&
          large->revert() == prototype::RequestStatus::queued) {
        resume_deferred_action_after_revert_ = true;
        (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
        set_status(_("Please wait for the current file operation to finish."));
      } else {
        clear_deferred_action();
        set_status(_("The document change could not be recorded."));
      }
      return;
    }
#endif
    discard_active_draft();
    document_->revert();
    sync_text_area();
    perform_deferred_action();
    return;
  }
  if (choice != UnsavedChoice::save) {
    clear_deferred_action();
    return;
  }

#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (current_document_is_large()) {
    resume_deferred_action_after_save_ = true;
    show_file_chooser(PLAINROOT_TOOLKIT_FILE_CHOOSER_SAVE_FILE);
    if (pending_file_chooser_mode_ !=
        PLAINROOT_TOOLKIT_FILE_CHOOSER_SAVE_FILE) {
      resume_deferred_action_after_save_ = false;
      clear_deferred_action();
    }
    return;
  }
#endif

  if (!document_->has_path()) {
    resume_deferred_action_after_save_ = true;
    show_file_chooser(PLAINROOT_TOOLKIT_FILE_CHOOSER_SAVE_FILE);
    if (pending_file_chooser_mode_ !=
        PLAINROOT_TOOLKIT_FILE_CHOOSER_SAVE_FILE) {
      resume_deferred_action_after_save_ = false;
      clear_deferred_action();
    }
    return;
  }

  const bool overwrite_external =
      !active_open_document_->pending_overwrite_path.empty();
  const std::string path =
      overwrite_external ? active_open_document_->pending_overwrite_path
                         : document_->path();
  if (save_to(path, overwrite_external))
    perform_deferred_action();
  else
    clear_deferred_action();
}

void EditorUi::perform_deferred_action() {
  const auto action = deferred_action_;
  const auto document_id = deferred_open_document_id_;
  clear_deferred_action();
  if (action == FileAction::close_open_document)
    close_open_document(document_id);
  else
    perform_file_action(action);
}

void EditorUi::clear_deferred_action() {
  deferred_action_ = FileAction::none;
  deferred_open_document_id_ = 0;
  unsaved_choice_ = UnsavedChoice::none;
  resume_deferred_action_after_save_ = false;
  resume_deferred_action_after_revert_ = false;
}

} // namespace plainroot::editor
