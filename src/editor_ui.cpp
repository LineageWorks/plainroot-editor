#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/theme.h>

#include <array>
#include <string_view>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

std::uint32_t length(const char* text) {
  return static_cast<std::uint32_t>(std::string_view(text).size());
}

void set_error(std::string* error, const char* message) {
  if (error != nullptr) *error = message;
}

}  // namespace

EditorUi::~EditorUi() {
  shutdown_file_operations();
  if (app_bar_ != nullptr) plainroot_toolkit_app_bar_destroy(app_bar_);
  if (context_ != nullptr) plainroot_ui_context_destroy(context_);
}

bool EditorUi::initialize(const std::string& font_path,
                          const char* language_tag, std::string* error) {
  plainroot_ui_theme_v5 theme{};
  theme.struct_size = sizeof(theme);
  if (plainroot_ui_theme_default_v5(PLAINROOT_UI_THEME_DARK, &theme) !=
      PLAINROOT_UI_RESULT_OK) {
    set_error(error, _("Unable to load the default Material theme."));
    return false;
  }

  plainroot_ui_context_options_v1 base{};
  base.struct_size = sizeof(base);
  text_direction_ =
      plainroot_i18n_get_layout_direction_for_tag_v1(language_tag) ==
              PLAINROOT_I18N_LAYOUT_DIRECTION_RTL
          ? PLAINROOT_UI_TEXT_RTL
          : PLAINROOT_UI_TEXT_LTR;
  base.text_direction = text_direction_;
  base.language = language_tag;
  plainroot_ui_context_options_v2 v2{};
  v2.struct_size = sizeof(v2);
  v2.base = base;
  plainroot_ui_context_options_v3 v3{};
  v3.struct_size = sizeof(v3);
  v3.base = v2;
  v3.theme = &theme.base.base.base;
  plainroot_ui_context_options_v4 v4{};
  v4.struct_size = sizeof(v4);
  v4.base = v3;
  v4.theme = &theme.base.base;
  plainroot_ui_context_options_v5 v5{};
  v5.struct_size = sizeof(v5);
  v5.base = v4;
  v5.theme = &theme.base;

  plainroot_toolkit_font_resolver_options_v1 font_options{};
  font_options.struct_size = sizeof(font_options);
  font_options.language = language_tag;
  font_options.font_file_utf8 = font_path.empty() ? nullptr : font_path.c_str();
  auto* fonts = plainroot_toolkit_font_set_create_v1(&font_options);
  if (fonts == nullptr) {
    set_error(error, _("Unable to resolve system fonts for the active language."));
    return false;
  }
  context_ = plainroot_toolkit_ui_context_create_with_fonts_v1(fonts, &v5);
  plainroot_toolkit_font_set_destroy(fonts);
  if (context_ == nullptr) {
    set_error(error, _("Unable to create the editor interface."));
    return false;
  }
  if (!initialize_open_documents(error)) return false;
  return build(error);
}

bool EditorUi::append(plainroot_ui_widget* parent, plainroot_ui_widget* child,
                      std::string* error) {
  if (parent != nullptr && child != nullptr &&
      plainroot_ui_widget_add_child_v1(parent, child) == PLAINROOT_UI_RESULT_OK)
    return true;
  set_error(error, _("Unable to assemble the editor interface."));
  return false;
}

plainroot_ui_widget* EditorUi::make_button(const char* label,
                                           std::string* error) {
  auto* button = plainroot_ui_button_create_v1(
      context_, label, length(label), 0.0F, button_activated, this);
  if (button == nullptr) {
    set_error(error, _("Unable to create an editor control."));
    return nullptr;
  }
  if (plainroot_ui_widget_set_text_direction_v1(button, text_direction_) !=
      PLAINROOT_UI_RESULT_OK) {
    set_error(error, _("Unable to create an editor control."));
    return nullptr;
  }
  return button;
}

bool EditorUi::build(std::string* error) {
  if (!build_file_menu(error)) return false;

  const char* initial_title = _("Untitled");
  const char* file_menu_name = _("File menu");
  plainroot_toolkit_app_bar_action_v1 file_menu_action{};
  file_menu_action.struct_size = sizeof(file_menu_action);
  file_menu_action.icon = PLAINROOT_UI_ICON_MENU;
  file_menu_action.accessible_name_utf8 = file_menu_name;
  file_menu_action.accessible_name_length = length(file_menu_name);
  file_menu_action.activated = file_menu_action_activated;
  file_menu_action.user_data = this;
  plainroot_toolkit_app_bar_options_v1 app_bar_options{};
  app_bar_options.struct_size = sizeof(app_bar_options);
  app_bar_options.title_utf8 = initial_title;
  app_bar_options.title_length = length(initial_title);
  app_bar_options.actions = &file_menu_action;
  app_bar_options.action_count = 1;
  if (plainroot_toolkit_app_bar_create_v1(context_, &app_bar_options,
                                          &app_bar_) !=
      PLAINROOT_TOOLKIT_RESULT_OK) {
    set_error(error, _("Unable to assemble the editor interface."));
    return false;
  }

  auto* root = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 0.0F, 1.0F);
  auto* padding = plainroot_ui_padding_create_v1(
      context_, 12.0F, 8.0F, 12.0F, 8.0F, 1.0F);
  auto* content = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 8.0F, 1.0F);
  open_documents_scroll_ = plainroot_ui_horizontal_scroll_area_create_v1(
      context_, 0.0F, 0.0F);
  open_documents_strip_ = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_HORIZONTAL, 4.0F, 0.0F);
  auto* actions = plainroot_ui_wrap_create_v1(context_, 6.0F, 6.0F, 0.0F);
  editor_pane_ = plainroot_ui_split_pane_create_v1(
      context_, PLAINROOT_UI_AXIS_HORIZONTAL, 0.25F, 0.0F, 320.0F, 1.0F,
      1.0F);
  folder_sidebar_ = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 8.0F, 1.0F);
  auto* sidebar_heading = plainroot_ui_label_create_v1(
      context_, _("Untitled files"), length(_("Untitled files")),
      PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0.0F);
  auto* sidebar_scroll = plainroot_ui_vertical_scroll_area_create_v1(
      context_, 220.0F, 0.0F, 1.0F);
  sidebar_scroll_content_ = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 6.0F, 0.0F);
  recovery_draft_list_ = plainroot_ui_list_create_v1(context_, 0.0F);
  const char* empty_drafts_message = _("No untitled files.");
  recovery_draft_empty_label_ = plainroot_ui_label_create_v1(
      context_, empty_drafts_message, length(empty_drafts_message),
      PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 0.0F);
  folder_heading_ = plainroot_ui_label_create_v1(
      context_, _("Files"), length(_("Files")),
      PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0.0F);
  folder_file_list_ = plainroot_ui_list_create_v1(context_, 1.0F);
  const char* empty_folder_message = _("No files in this folder.");
  folder_empty_label_ = plainroot_ui_label_create_v1(
      context_, empty_folder_message, length(empty_folder_message),
      PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 0.0F);
  if (root == nullptr || padding == nullptr || content == nullptr ||
      open_documents_scroll_ == nullptr || open_documents_strip_ == nullptr ||
      actions == nullptr || editor_pane_ == nullptr ||
      folder_sidebar_ == nullptr || sidebar_heading == nullptr ||
      sidebar_scroll == nullptr || sidebar_scroll_content_ == nullptr ||
      recovery_draft_list_ == nullptr || recovery_draft_empty_label_ == nullptr ||
      folder_heading_ == nullptr || folder_file_list_ == nullptr ||
      folder_empty_label_ == nullptr ||
      !append(root, plainroot_toolkit_app_bar_get_widget_v1(app_bar_), error) ||
      !append(root, padding, error) || !append(padding, content, error) ||
      !append(content, open_documents_scroll_, error) ||
      !append(open_documents_scroll_, open_documents_strip_, error) ||
      !append(content, actions, error) ||
      !append(content, editor_pane_, error) ||
      !append(editor_pane_, folder_sidebar_, error) ||
      !append(folder_sidebar_, sidebar_heading, error) ||
      !append(folder_sidebar_, sidebar_scroll, error) ||
      !append(sidebar_scroll, sidebar_scroll_content_, error) ||
      !append(sidebar_scroll_content_, recovery_draft_list_, error) ||
      !append(sidebar_scroll_content_, recovery_draft_empty_label_, error) ||
      !append(sidebar_scroll_content_, folder_heading_, error) ||
      !append(sidebar_scroll_content_, folder_file_list_, error) ||
      !append(sidebar_scroll_content_, folder_empty_label_, error))
    return false;
  (void)plainroot_ui_widget_set_visible_v1(folder_sidebar_, 0);
  (void)plainroot_ui_widget_set_visible_v1(folder_heading_, 0);
  (void)plainroot_ui_widget_set_visible_v1(folder_file_list_, 0);
  (void)plainroot_ui_widget_set_visible_v1(folder_empty_label_, 0);
  (void)plainroot_ui_widget_set_accessible_name_v1(
      folder_sidebar_, _("Editor sidebar"), length(_("Editor sidebar")));
  (void)plainroot_ui_widget_set_accessible_name_v1(
      recovery_draft_list_, _("Untitled files"), length(_("Untitled files")));
  (void)plainroot_ui_widget_set_accessible_name_v1(
      folder_file_list_, _("Files in selected folder"),
      length(_("Files in selected folder")));
  (void)plainroot_ui_widget_set_accessible_name_v1(
      open_documents_scroll_, _("Open files"), length(_("Open files")));

  undo_button_ = make_button(_("Undo"), error);
  redo_button_ = make_button(_("Redo"), error);
  find_button_ = make_button(_("Find and Replace"), error);
  go_to_line_button_ = make_button(_("Go to Line"), error);
  revert_button_ = make_button(_("Revert"), error);
  const std::array<plainroot_ui_widget*, 5> action_buttons = {
      undo_button_, redo_button_, find_button_, go_to_line_button_,
      revert_button_};
  for (auto* button : action_buttons) {
    if (button == nullptr || !append(actions, button, error)) return false;
    (void)plainroot_ui_button_set_style_v1(
        button, PLAINROOT_UI_BUTTON_STYLE_FLAT);
  }

  const auto& text = document_->text();
  text_area_ = plainroot_ui_text_area_create_v1(
      context_, text.data(), static_cast<std::uint32_t>(text.size()), nullptr,
      0, static_cast<std::uint32_t>(Document::kMaximumFileBytes), 32, 1.0F,
      text_changed, this);
  if (text_area_ == nullptr ||
      !append(editor_pane_, text_area_, error) ||
      plainroot_ui_widget_set_accessible_name_v1(
          text_area_, _("Document text"), length(_("Document text"))) !=
          PLAINROOT_UI_RESULT_OK) {
    set_error(error, _("Unable to create the document editing area."));
    return false;
  }

  const char* ready = _("Ready.");
  status_label_ = plainroot_ui_label_create_v1(
      context_, ready, length(ready),
      PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 0.0F);
  if (status_label_ == nullptr || !append(content, status_label_, error))
    return false;

  if (!build_prompt_dialog(error) || !build_find_dialog(error) ||
      !build_unsaved_dialog(error))
    return false;
  if (plainroot_ui_context_set_root_v1(context_, root) !=
      PLAINROOT_UI_RESULT_OK) {
    set_error(error, _("Unable to create the editor interface."));
    return false;
  }
  update_title();
  update_status_position();
  refresh_open_documents();
  return true;
}

}  // namespace plainroot::editor
