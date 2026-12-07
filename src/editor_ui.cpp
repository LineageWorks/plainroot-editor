#include "editor_ui.hpp"

#include <gio/gio.h>
#include <plainroot/i18n/i18n.h>
#include <plainroot/image/image.h>
#include <plainroot/ui/content.h>
#include <plainroot/ui/theme.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <string_view>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

constexpr float kSidebarMinimumWidth = 240.0F;

std::uint32_t length(const char* text) {
  return static_cast<std::uint32_t>(std::string_view(text).size());
}

void set_error(std::string* error, const char* message) {
  if (error != nullptr) *error = message;
}

std::string hyprland_controller() {
  const char* instance = g_getenv("HYPRLAND_INSTANCE_SIGNATURE");
  if (instance == nullptr || *instance == '\0') return {};
  const std::filesystem::path name(instance);
  if (name != name.filename() || name == "." || name == "..") return {};
  const auto socket = std::filesystem::path(g_get_user_runtime_dir()) /
                      "hypr" / name / ".socket.sock";
  std::error_code error;
  if (!std::filesystem::is_socket(socket, error)) return {};
  g_autofree char* path = g_find_program_in_path("hyprctl");
  return path ? path : "";
}

#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
std::shared_ptr<plainroot_render_text_context> create_shaping_context(
    const plainroot_toolkit_font_set* fonts) {
  if (fonts == nullptr)
    return {};
  try {
    std::vector<plainroot_render_text_font_source_v1> sources;
    const std::size_t face_count =
        plainroot_toolkit_font_set_face_count(fonts);
    sources.reserve(face_count);
    for (std::size_t index = 0; index < face_count; ++index) {
      plainroot_toolkit_font_face_info_v1 face{};
      face.struct_size = sizeof(face);
      if (!plainroot_toolkit_font_set_face_v1(fonts, index, &face))
        return {};
      plainroot_render_text_font_source_v1 source{};
      source.struct_size = sizeof(source);
      source.font_data = face.font_data;
      source.font_data_size = face.font_data_size;
      source.face_index = face.face_index;
      sources.push_back(source);
    }
    plainroot_render_text_context_options_v3 options{};
    options.struct_size = sizeof(options);
    options.fonts = sources.data();
    options.font_count = sources.size();
    auto* context = plainroot_render_text_context_create_v3(&options);
    return context == nullptr
               ? std::shared_ptr<plainroot_render_text_context>{}
               : std::shared_ptr<plainroot_render_text_context>(
                     context, plainroot_render_text_context_destroy);
  } catch (...) {
    return {};
  }
}
#endif

}  // namespace

EditorUi::~EditorUi() {
  cancel_highlight();
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (large_document_selection_sync_lifetime_ != nullptr)
    large_document_selection_sync_lifetime_->owner = nullptr;
  if (large_document_save_profile_ != nullptr)
    large_document_save_profile_->stop();
#endif
  shutdown_file_operations();
  if (app_bar_ != nullptr) plainroot_toolkit_app_bar_destroy(app_bar_);
  if (context_ != nullptr) plainroot_ui_context_destroy(context_);
}

void EditorUi::shutdown_ui_context() {
  cancel_highlight();
  if (app_bar_ != nullptr) {
    plainroot_toolkit_app_bar_destroy(app_bar_);
    app_bar_ = nullptr;
  }
  if (context_ != nullptr) {
    plainroot_ui_context_destroy(context_);
    context_ = nullptr;
    text_area_ = nullptr;
  }
  text_analysis_application_ = nullptr;
}

bool EditorUi::initialize(const std::string& font_path,
                          const char* language_tag, std::string* error) {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  try {
    large_document_selection_sync_lifetime_ =
        std::make_shared<LargeDocumentSelectionSyncLifetime>();
    large_document_selection_sync_lifetime_->owner = this;
  } catch (...) {
    set_error(error, _("Unable to create the editor interface."));
    return false;
  }
#endif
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
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  large_document_shaping_context_ = create_shaping_context(fonts);
  large_document_shaping_language_ =
      language_tag != nullptr && language_tag[0] != '\0' ? language_tag : "und";
#endif
  plainroot_toolkit_font_set_destroy(fonts);
  if (context_ == nullptr
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
      || large_document_shaping_context_ == nullptr
#endif
  ) {
    if (context_ != nullptr) {
      plainroot_ui_context_destroy(context_);
      context_ = nullptr;
    }
    set_error(error, _("Unable to create the editor interface."));
    return false;
  }
  document_ = nullptr;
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

void EditorUi::toggle_floating_mode() {
  if (window_ == nullptr || hyprctl_.empty()) return;
  const std::string request =
      "for _, window in pairs(hl.get_windows()) do if window.pid == " +
      std::to_string(getpid()) + " and window.class == 'org.plainroot.Editor' then "
      "hl.dispatch(hl.dsp.window.float({action='toggle', window=window})); "
      "return end end";
  g_autoptr(GError) error = nullptr;
  g_autoptr(GSubprocess) command = g_subprocess_new(
      G_SUBPROCESS_FLAGS_STDOUT_SILENCE, &error, hyprctl_.c_str(), "eval",
      request.c_str(), nullptr);
  if (command == nullptr) {
    set_status(_("Unable to toggle floating mode."));
    return;
  }
  g_subprocess_wait_check_async(
      command, nullptr, [](GObject* object, GAsyncResult* result, gpointer) {
        g_autoptr(GError) error = nullptr;
        if (!g_subprocess_wait_check_finish(G_SUBPROCESS(object), result,
                                            &error) && error != nullptr)
          std::fprintf(stderr, "plainroot-editor: %s\n", error->message);
      }, nullptr);
}

void EditorUi::load_window_icon() {
  float surface[4]{};
  plainroot_ui_context_theme_color_v5(context_, PLAINROOT_UI_COLOR_SURFACE_V3,
                                      surface);
  const bool dark = 0.2126F * surface[0] + 0.7152F * surface[1] +
                         0.0722F * surface[2] < 0.5F;
  const auto relative = std::filesystem::path("icons") /
      (dark ? "Plainroot-Dark" : "Plainroot-Light") /
      "48x48/apps/plainroot-editor.png";
  const auto load = [&](const char* directory) {
    plainroot_image* raw = nullptr;
    const auto path = std::filesystem::path(directory) / relative;
    if (plainroot_image_load_file_v1(path.c_str(), &raw, nullptr, 0) !=
        PLAINROOT_IMAGE_RESULT_OK)
      return false;
    const std::unique_ptr<plainroot_image, decltype(&plainroot_image_destroy)>
        image(raw, plainroot_image_destroy);
    plainroot_image_data_v1 pixels{};
    pixels.struct_size = sizeof(pixels);
    if (plainroot_image_get_data_v1(image.get(), &pixels) !=
        PLAINROOT_IMAGE_RESULT_OK)
      return false;
    const plainroot_toolkit_image_data_v1 data{
        sizeof(data), pixels.width, pixels.height, pixels.row_stride,
        pixels.rgba, pixels.byte_count};
    plainroot_render_image_id resource{};
    if (plainroot_toolkit_window_create_image_v1(window_, &data, &resource,
                                                 nullptr, 0) !=
        PLAINROOT_TOOLKIT_RESULT_OK)
      return false;
    if (plainroot_toolkit_app_bar_set_brand_image_v1(
            app_bar_, resource, pixels.width, pixels.height) !=
        PLAINROOT_TOOLKIT_RESULT_OK) {
      (void)plainroot_toolkit_window_destroy_image_v1(window_, resource, nullptr, 0);
      return false;
    }
    (void)plainroot_toolkit_window_request_redraw(window_);
    return true;
  };
  if (load(g_get_user_data_dir())) return;
  for (auto directories = g_get_system_data_dirs(); *directories; ++directories)
    if (load(*directories)) return;
}

bool EditorUi::build(std::string* error) {
  if (!build_file_menu(error) || !build_edit_menu(error) ||
      !build_view_menu(error))
    return false;

  const char* initial_title = _("Plainroot Editor");
  const char* file_menu_name = _("File menu");
  const char* edit_menu_name = _("Edit menu");
  const char* close_name = _("Close Editor");
  const char* float_name = _("Toggle floating mode");
  hyprctl_ = hyprland_controller();
  const plainroot_toolkit_app_bar_action_v2 window_actions[]{
      {sizeof(plainroot_toolkit_app_bar_action_v2), 1,
       PLAINROOT_UI_ICON_DESKTOP_WINDOWS, float_name, length(float_name), 1,
       [](void* data, plainroot_ui_widget*) {
         static_cast<EditorUi*>(data)->toggle_floating_mode();
       }, this},
      {sizeof(plainroot_toolkit_app_bar_action_v2), 2, PLAINROOT_UI_ICON_CLOSE,
       close_name, length(close_name), 1, [](void* data, plainroot_ui_widget*) {
         static_cast<EditorUi*>(data)->activate_file_action(FileAction::exit);
       }, this},
  };
  const bool floating_action = !hyprctl_.empty();
  plainroot_toolkit_app_bar_options_v2 app_bar_options{};
  app_bar_options.struct_size = sizeof(app_bar_options);
  app_bar_options.base = {sizeof(app_bar_options.base), initial_title,
                          length(initial_title), nullptr, 0};
  if (plainroot_toolkit_app_bar_create_v2(context_, &app_bar_options,
                                          &app_bar_) !=
      PLAINROOT_TOOLKIT_RESULT_OK ||
      plainroot_toolkit_app_bar_set_actions_v2(
          app_bar_, nullptr, window_actions + (floating_action ? 0 : 1),
          floating_action ? 2U : 1U) !=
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
  editor_area_ = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 0.0F, 1.0F);
  auto* toolbar = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_HORIZONTAL, 8.0F, 0.0F);
  auto* file_button = plainroot_ui_icon_button_create_v1(
      context_, PLAINROOT_UI_ICON_MENU, file_menu_name, length(file_menu_name),
      0.0F, file_menu_action_activated, this);
  auto* edit_button = plainroot_ui_icon_button_create_v1(
      context_, PLAINROOT_UI_ICON_EDIT, edit_menu_name, length(edit_menu_name),
      0.0F, edit_menu_action_activated, this);
  auto* toolbar_spacer = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_HORIZONTAL, 0.0F, 1.0F);
  file_navigation_button_ = plainroot_ui_button_create_v1(
      context_, _("Files"), length(_("Files")), 0.0F, button_activated, this);
  const bool rtl_layout = text_direction_ == PLAINROOT_UI_TEXT_RTL;
  editor_pane_ = plainroot_ui_split_pane_create_v1(
      context_, PLAINROOT_UI_AXIS_HORIZONTAL,
      rtl_layout ? 0.75F : 0.25F,
      rtl_layout ? 320.0F : 0.0F,
      rtl_layout ? 0.0F : 320.0F, 1.0F, 1.0F);
  sidebar_slot_ = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 0.0F, 1.0F);
  folder_sidebar_ = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 8.0F, 1.0F);
  navigation_sheet_ = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 8.0F, 1.0F);
  auto* navigation_sheet_header = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_HORIZONTAL, 8.0F, 0.0F);
  auto* navigation_sheet_title = plainroot_ui_label_create_v1(
      context_, _("Files"), length(_("Files")),
      PLAINROOT_UI_COLOR_ON_SURFACE_V3, 1.0F);
  const char* hide_files_label = _("Hide Files");
  navigation_sheet_close_button_ = plainroot_ui_icon_button_create_v1(
      context_, PLAINROOT_UI_ICON_CLOSE, hide_files_label,
      length(hide_files_label), 0.0F, button_activated, this);
  auto* sidebar_scroll = plainroot_ui_vertical_scroll_area_create_v1(
      context_, 220.0F, 0.0F, 1.0F);
  sidebar_scroll_content_ = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 8.0F, 0.0F);
  open_documents_disclosure_ = plainroot_ui_disclosure_create_v1(
      context_, _("Open files"), length(_("Open files")), 1, 0.0F,
      nullptr, nullptr);
  open_documents_list_ = plainroot_ui_list_create_v1(context_, 0.0F);
  recovery_disclosure_ = plainroot_ui_disclosure_create_v1(
      context_, _("Unsaved drafts"), length(_("Unsaved drafts")), 1, 0.0F,
      nullptr, nullptr);
  recovery_draft_list_ = plainroot_ui_list_create_v1(context_, 0.0F);
  folder_disclosure_ = plainroot_ui_disclosure_create_v1(
      context_, _("Open directory"), length(_("Open directory")), 1, 0.0F,
      nullptr, nullptr);
  const char* close_folder_label = _("Close folder");
  folder_close_button_ = plainroot_ui_icon_button_create_v1(
      context_, PLAINROOT_UI_ICON_CLOSE, close_folder_label,
      length(close_folder_label), 0.0F, button_activated, this);
  folder_heading_ = plainroot_ui_label_create_v1(
      context_, _("Files"), length(_("Files")),
      PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0.0F);
  const char* folder_tree_name = _("Files in selected folder");
  folder_tree_ = plainroot_ui_tree_create_v1(
      context_, folder_tree_name, length(folder_tree_name), 1.0F,
      tree_event, this);
  const char* empty_folder_message = _("No files in this folder.");
  folder_empty_label_ = plainroot_ui_label_create_v1(
      context_, empty_folder_message, length(empty_folder_message),
      PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 0.0F);
  if (root == nullptr || padding == nullptr || content == nullptr ||
      editor_area_ == nullptr || toolbar == nullptr || file_button == nullptr ||
      edit_button == nullptr || toolbar_spacer == nullptr ||
      file_navigation_button_ == nullptr || editor_pane_ == nullptr ||
      sidebar_slot_ == nullptr || folder_sidebar_ == nullptr ||
      navigation_sheet_ == nullptr || navigation_sheet_header == nullptr ||
      navigation_sheet_title == nullptr ||
      navigation_sheet_close_button_ == nullptr ||
      sidebar_scroll == nullptr || sidebar_scroll_content_ == nullptr ||
      open_documents_disclosure_ == nullptr || open_documents_list_ == nullptr ||
      recovery_disclosure_ == nullptr || folder_disclosure_ == nullptr ||
      recovery_draft_list_ == nullptr || folder_close_button_ == nullptr ||
      folder_heading_ == nullptr || folder_tree_ == nullptr ||
      folder_empty_label_ == nullptr) {
    set_error(error, _("Unable to create the editor interface."));
    return false;
  }
  if (plainroot_ui_widget_set_minimum_size_v1(
          folder_sidebar_, kSidebarMinimumWidth, 0.0F) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_minimum_size_v1(
          sidebar_slot_, kSidebarMinimumWidth, 0.0F) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_accessible_name_v1(
          navigation_sheet_, _("Files"), length(_("Files"))) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_accessible_name_v1(
          file_navigation_button_, _("Show Files"),
          length(_("Show Files"))) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_tooltip_v1(
          file_navigation_button_, _("Show Files"),
          length(_("Show Files"))) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_tooltip_v1(
          navigation_sheet_close_button_, hide_files_label,
          length(hide_files_label)) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_button_set_style_v1(
          file_navigation_button_, PLAINROOT_UI_BUTTON_STYLE_FILLED_TONAL) !=
          PLAINROOT_UI_RESULT_OK) {
    set_error(error, _("Unable to assemble the editor interface."));
    return false;
  }
  (void)plainroot_ui_widget_set_tooltip_v1(file_button, file_menu_name,
                                          length(file_menu_name));
  (void)plainroot_ui_widget_set_tooltip_v1(edit_button, edit_menu_name,
                                          length(edit_menu_name));
  (void)plainroot_ui_widget_set_surface_color_role_v1(
      folder_sidebar_, PLAINROOT_UI_COLOR_SURFACE_CONTAINER_LOW_V3);
  (void)plainroot_ui_widget_set_corner_radius_v1(folder_sidebar_, 12.0F);
  if (!append(toolbar, file_button, error) || !append(toolbar, edit_button, error) ||
      !append(toolbar, toolbar_spacer, error) ||
      !append(toolbar, file_navigation_button_, error) ||
      !append(navigation_sheet_header, navigation_sheet_title, error) ||
      !append(navigation_sheet_header, navigation_sheet_close_button_, error) ||
      !append(navigation_sheet_, navigation_sheet_header, error))
    return false;
  if (plainroot_ui_disclosure_set_header_action_v1(
          folder_disclosure_, folder_close_button_) != PLAINROOT_UI_RESULT_OK) {
    set_error(error, _("Unable to add the folder close action."));
    return false;
  }
  if (!append(root, plainroot_toolkit_app_bar_get_widget_v1(app_bar_), error) ||
      !append(root, padding, error) || !append(padding, content, error) ||
      !append(content, toolbar, error) ||
      !append(content, editor_pane_, error) ||
      !append(editor_pane_, rtl_layout ? editor_area_ : sidebar_slot_, error) ||
      !append(sidebar_slot_, folder_sidebar_, error) ||
      !append(folder_sidebar_, sidebar_scroll, error) ||
      !append(sidebar_scroll, sidebar_scroll_content_, error) ||
      !append(sidebar_scroll_content_, open_documents_disclosure_, error) ||
      !append(open_documents_disclosure_, open_documents_list_, error) ||
      !append(sidebar_scroll_content_, recovery_disclosure_, error) ||
      !append(recovery_disclosure_, recovery_draft_list_, error) ||
      !append(sidebar_scroll_content_, folder_disclosure_, error) ||
      !append(folder_disclosure_, folder_heading_, error) ||
      !append(folder_disclosure_, folder_tree_, error) ||
      !append(folder_disclosure_, folder_empty_label_, error) ||
      !append(editor_pane_, rtl_layout ? sidebar_slot_ : editor_area_, error))
    return false;
  if (plainroot_ui_widget_set_text_direction_v1(
          open_documents_disclosure_, text_direction_) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_text_direction_v1(
          folder_disclosure_, text_direction_) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_text_direction_v1(
          folder_tree_, text_direction_) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_tooltip_v1(
          folder_close_button_, close_folder_label,
          length(close_folder_label)) != PLAINROOT_UI_RESULT_OK) {
    set_error(error, _("Unable to assemble the editor interface."));
    return false;
  }
  (void)plainroot_ui_widget_set_visible_v1(folder_sidebar_, 0);
  (void)plainroot_ui_widget_set_visible_v1(folder_disclosure_, 0);
  (void)plainroot_ui_widget_set_accessible_name_v1(
      folder_sidebar_, _("Editor sidebar"), length(_("Editor sidebar")));
  (void)plainroot_ui_widget_set_accessible_name_v1(
      open_documents_list_, _("Open files"), length(_("Open files")));
  (void)plainroot_ui_widget_set_accessible_name_v1(
      recovery_draft_list_, _("Unsaved drafts"), length(_("Unsaved drafts")));
  if (!build_find_panel(error) || !build_welcome_view(error)) return false;
  const char* initial_text = document_ == nullptr ? ""
                                                  : document_->text().data();
  const std::uint32_t initial_text_length =
      document_ == nullptr
          ? 0U
          : static_cast<std::uint32_t>(document_->text().size());
  text_area_ = plainroot_ui_text_area_create_v1(
      context_, initial_text, initial_text_length, nullptr,
      0, static_cast<std::uint32_t>(Document::kMaximumFileBytes), 32, 1.0F,
      text_changed, this);
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  const char* line_seek_label = _("Position in long line");
  const char* line_seek_description =
      _("Move the caret to a position in the active long line.");
  large_document_line_seek_slider_ = plainroot_ui_slider_create_v1(
      context_, line_seek_label, length(line_seek_label), 0.0, 1.0, 0.0,
      0.0, 0.0F, large_document_line_seek_changed, this);
#endif
  if (text_area_ == nullptr ||
      plainroot_ui_text_area_set_selection_callback_v1(
          text_area_, text_selection_changed, this) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_text_area_set_async_paragraph_analysis_v1(text_area_, 1) !=
          PLAINROOT_UI_RESULT_OK ||
      !append(editor_area_, text_area_, error) ||
      plainroot_ui_widget_set_accessible_name_v1(
          text_area_, _("Document text"), length(_("Document text"))) !=
          PLAINROOT_UI_RESULT_OK
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
      || large_document_line_seek_slider_ == nullptr ||
         !append(editor_area_, large_document_line_seek_slider_, error) ||
         plainroot_ui_widget_set_accessible_name_v1(
             large_document_line_seek_slider_, line_seek_label,
             length(line_seek_label)) != PLAINROOT_UI_RESULT_OK ||
         plainroot_ui_widget_set_accessible_description_v1(
             large_document_line_seek_slider_, line_seek_description,
             length(line_seek_description)) != PLAINROOT_UI_RESULT_OK
#endif
      ) {
    set_error(error, _("Unable to create the document editing area."));
    return false;
  }
  (void)plainroot_ui_widget_set_visible_v1(text_area_, 0);
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  (void)plainroot_ui_widget_set_visible_v1(
      large_document_line_seek_slider_, 0);
  (void)plainroot_ui_widget_set_enabled_v1(
      large_document_line_seek_slider_, 0);
#endif

  auto* status_row = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_HORIZONTAL, 8.0F, 0.0F);
  auto* status_padding = plainroot_ui_padding_create_v1(
      context_, 12.0F, 6.0F, 12.0F, 6.0F, 0.0F);
  (void)plainroot_ui_widget_set_surface_color_role_v1(
      status_padding, PLAINROOT_UI_COLOR_SURFACE_CONTAINER_V3);
  const char* ready = _("Ready.");
  status_label_ = plainroot_ui_label_create_v1(
      context_, ready, length(ready),
      PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 1.0F);
  (void)plainroot_ui_label_set_typography_v1(status_label_,
                                             PLAINROOT_UI_LABEL_BODY_SMALL);
  (void)plainroot_ui_label_set_overflow_tooltip_v1(status_label_, 1);
  const char* cancel_clipboard_name = _("Cancel clipboard transfer");
  cancel_clipboard_button_ = plainroot_ui_button_create_v1(
      context_, _("Cancel"), length(_("Cancel")), 0.0F,
      button_activated, this);
  if (status_row == nullptr || status_padding == nullptr || status_label_ == nullptr ||
      cancel_clipboard_button_ == nullptr ||
      plainroot_ui_button_set_style_v1(
          cancel_clipboard_button_, PLAINROOT_UI_BUTTON_STYLE_TEXT) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_accessible_name_v1(
          cancel_clipboard_button_, cancel_clipboard_name,
          length(cancel_clipboard_name)) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_text_direction_v1(status_row, text_direction_) !=
          PLAINROOT_UI_RESULT_OK ||
      !append(root, status_padding, error) ||
      !append(status_padding, status_row, error) ||
      !append(status_row, status_label_, error) ||
      !append(status_row, cancel_clipboard_button_, error))
    return false;
  (void)plainroot_ui_widget_set_visible_v1(cancel_clipboard_button_, 0);

  if (!build_prompt_dialog(error) || !build_unsaved_dialog(error))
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
