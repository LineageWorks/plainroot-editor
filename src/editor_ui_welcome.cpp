#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>

#include <cstddef>
#include <string_view>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

std::uint32_t length(const char* text) {
  return static_cast<std::uint32_t>(std::string_view(text).size());
}

}  // namespace

bool EditorUi::build_welcome_view(std::string* error) {
  auto* alignment = plainroot_ui_alignment_create_v1(
      context_, PLAINROOT_UI_ALIGN_CENTER, PLAINROOT_UI_ALIGN_CENTER, 1.0F);
  welcome_view_ = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 16.0F, 0.0F);
  auto* title = plainroot_ui_label_create_v1(
      context_, _("Plainroot Editor"), length(_("Plainroot Editor")),
      PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0.0F);
  auto* message = plainroot_ui_label_create_v1(
      context_, _("Every character matters."),
      length(_("Every character matters.")),
      PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 0.0F);
  auto* actions = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 8.0F, 0.0F);
  welcome_open_file_button_ = plainroot_ui_button_create_v1(
      context_, _("Open file"), length(_("Open file")), 0.0F,
      button_activated, this);
  welcome_new_document_button_ = plainroot_ui_button_create_v1(
      context_, _("New document"), length(_("New document")), 0.0F,
      button_activated, this);
  welcome_open_folder_button_ = plainroot_ui_button_create_v1(
      context_, _("Open folder"), length(_("Open folder")), 0.0F,
      button_activated, this);

  if (alignment == nullptr || welcome_view_ == nullptr || title == nullptr ||
      message == nullptr || actions == nullptr ||
      welcome_open_file_button_ == nullptr ||
      welcome_new_document_button_ == nullptr ||
      welcome_open_folder_button_ == nullptr ||
      plainroot_ui_label_set_typography_v1(
          title, PLAINROOT_UI_LABEL_HEADLINE_MEDIUM) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_text_direction_v1(
          welcome_view_, text_direction_) != PLAINROOT_UI_RESULT_OK ||
      !append(editor_area_, alignment, error) ||
      !append(alignment, welcome_view_, error) ||
      !append(welcome_view_, title, error) ||
      !append(welcome_view_, message, error) ||
      !append(welcome_view_, actions, error) ||
      !append(actions, welcome_open_file_button_, error) ||
      !append(actions, welcome_new_document_button_, error) ||
      !append(actions, welcome_open_folder_button_, error)) {
    if (error != nullptr && error->empty())
      *error = _("Unable to create the welcome view.");
    return false;
  }

  const char* button_labels[] = {
      _("Open file"), _("New document"), _("Open folder")};
  plainroot_ui_widget* buttons[] = {
      welcome_open_file_button_, welcome_new_document_button_,
      welcome_open_folder_button_};
  for (std::size_t index = 0; index < 3; ++index) {
    auto* widget = buttons[index];
    const char* label = button_labels[index];
    if (plainroot_ui_widget_set_text_direction_v1(widget, text_direction_) !=
            PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_accessible_name_v1(
            widget, label, length(label)) != PLAINROOT_UI_RESULT_OK) {
      if (error != nullptr) *error = _("Unable to create the welcome view.");
      return false;
    }
  }

  (void)plainroot_ui_button_set_style_v1(
      welcome_open_file_button_, PLAINROOT_UI_BUTTON_STYLE_FILLED);
  (void)plainroot_ui_button_set_style_v1(
      welcome_new_document_button_, PLAINROOT_UI_BUTTON_STYLE_FILLED_TONAL);
  (void)plainroot_ui_button_set_style_v1(
      welcome_open_folder_button_, PLAINROOT_UI_BUTTON_STYLE_TEXT);
  (void)plainroot_ui_widget_set_accessible_name_v1(
      welcome_view_, _("Welcome"), length(_("Welcome")));
  (void)plainroot_ui_widget_set_visible_v1(welcome_view_, 1);
  return true;
}

void EditorUi::focus_welcome_action() {
  if (welcome_open_file_button_ != nullptr)
    (void)plainroot_ui_widget_accessibility_perform_action_v1(
        welcome_open_file_button_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
}

}  // namespace plainroot::editor
