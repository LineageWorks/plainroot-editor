#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/widgets.h>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

constexpr float kCompactNavigationMaximumWidth = 600.0F;
constexpr float kWideSidebarRatio = 0.25F;
constexpr float kSidebarMinimumWidth = 240.0F;
constexpr float kNavigationSheetWidth = 360.0F;

float split_ratio_for_sidebar(bool visible, std::uint32_t direction) {
  const bool rtl = direction == PLAINROOT_UI_TEXT_RTL;
  if (!visible) return rtl ? 1.0F : 0.0F;
  return rtl ? 1.0F - kWideSidebarRatio : kWideSidebarRatio;
}

}  // namespace

bool EditorUi::attach_window(plainroot_toolkit_window* window) {
  if (window == nullptr) return false;
  if (plainroot_toolkit_window_set_resize_callback_v1(
          window, window_resized, this) != PLAINROOT_TOOLKIT_RESULT_OK)
    return false;
  window_ = window;
  (void)plainroot_toolkit_window_set_first_frame_callback_v1(
      window, [](void* data, plainroot_toolkit_window*) {
        static_cast<EditorUi*>(data)->load_window_icon();
      }, this);
  return true;
}

void EditorUi::window_resized(
    void* user_data, plainroot_toolkit_window* window,
    const plainroot_toolkit_window_state_v1* state,
    const plainroot_ui_rect_v1* content_bounds) {
  (void)window;
  (void)state;
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr || content_bounds == nullptr) return;
  if (!self->move_sidebar_to_compact_navigation(
          content_bounds->width < kCompactNavigationMaximumWidth))
    self->set_status(_("Unable to update file navigation."));
}

bool EditorUi::move_sidebar_to_compact_navigation(bool compact) {
  if (compact == compact_layout_) {
    update_sidebar_visibility();
    return true;
  }

  if (navigation_sheet_open_ &&
      plainroot_ui_context_dismiss_modal_immediately_v1(context_) !=
          PLAINROOT_UI_RESULT_OK) {
    return false;
  }

  if (compact) {
    if (plainroot_ui_widget_set_minimum_size_v1(sidebar_slot_, 0.0F, 0.0F) !=
            PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_remove_child_v1(sidebar_slot_, folder_sidebar_) !=
            PLAINROOT_UI_RESULT_OK) {
      (void)plainroot_ui_widget_set_minimum_size_v1(
          sidebar_slot_, kSidebarMinimumWidth, 0.0F);
      return false;
    }
    if (plainroot_ui_widget_add_child_v1(navigation_sheet_, folder_sidebar_) !=
        PLAINROOT_UI_RESULT_OK) {
      (void)plainroot_ui_widget_add_child_v1(sidebar_slot_, folder_sidebar_);
      (void)plainroot_ui_widget_set_minimum_size_v1(
          sidebar_slot_, kSidebarMinimumWidth, 0.0F);
      return false;
    }
  } else {
    if (plainroot_ui_widget_set_minimum_size_v1(
            sidebar_slot_, kSidebarMinimumWidth, 0.0F) !=
        PLAINROOT_UI_RESULT_OK) {
      return false;
    }
    if (plainroot_ui_widget_remove_child_v1(navigation_sheet_, folder_sidebar_) !=
        PLAINROOT_UI_RESULT_OK) {
      (void)plainroot_ui_widget_set_minimum_size_v1(sidebar_slot_, 0.0F, 0.0F);
      return false;
    }
    if (plainroot_ui_widget_add_child_v1(sidebar_slot_, folder_sidebar_) !=
        PLAINROOT_UI_RESULT_OK) {
      (void)plainroot_ui_widget_add_child_v1(navigation_sheet_, folder_sidebar_);
      (void)plainroot_ui_widget_set_minimum_size_v1(sidebar_slot_, 0.0F, 0.0F);
      return false;
    }
  }

  compact_layout_ = compact;
  update_sidebar_visibility();
  return true;
}

void EditorUi::update_file_navigation_layout(bool has_content) {
  has_content = has_content && !focus_mode_;
  const bool show_sidebar =
      has_content && !compact_layout_ && sidebar_expanded_;
  if (sidebar_slot_ != nullptr)
    (void)plainroot_ui_widget_set_visible_v1(sidebar_slot_, show_sidebar ? 1 : 0);
  if (folder_sidebar_ != nullptr)
    (void)plainroot_ui_widget_set_visible_v1(folder_sidebar_, has_content ? 1 : 0);
  if (file_navigation_button_ != nullptr) {
    (void)plainroot_ui_widget_set_visible_v1(
        file_navigation_button_, has_content ? 1 : 0);
    const char* action_name = show_sidebar ? _("Hide Files") : _("Show Files");
    (void)plainroot_ui_widget_set_accessible_name_v1(
        file_navigation_button_, action_name,
        static_cast<std::uint32_t>(std::char_traits<char>::length(action_name)));
    (void)plainroot_ui_widget_set_tooltip_v1(
        file_navigation_button_, action_name,
        static_cast<std::uint32_t>(std::char_traits<char>::length(action_name)));
  }
  if (editor_pane_ != nullptr)
    (void)plainroot_ui_split_pane_set_ratio_v1(
        editor_pane_, split_ratio_for_sidebar(show_sidebar, text_direction_));

  if (!has_content && navigation_sheet_open_)
    dismiss_file_navigation();
}

void EditorUi::toggle_file_navigation() {
  if (focus_mode_) return;
  const bool has_content = !open_documents_.empty() || !folder_path_.empty() ||
                           !recovery_drafts_.empty();
  if (!has_content) return;
  if (compact_layout_) {
    if (navigation_sheet_open_)
      dismiss_file_navigation();
    else
      show_file_navigation();
    return;
  }

  sidebar_expanded_ = !sidebar_expanded_;
  update_sidebar_visibility();
}

void EditorUi::show_file_navigation() {
  if (focus_mode_ || !compact_layout_ || navigation_sheet_open_ ||
      context_ == nullptr)
    return;
  const bool has_content = !open_documents_.empty() || !folder_path_.empty() ||
                           !recovery_drafts_.empty();
  if (!has_content) return;

  plainroot_ui_modal_options_v1 options{};
  options.struct_size = sizeof(options);
  options.dismiss_on_escape = 1;
  options.dismiss_on_backdrop = 1;
  options.width = kNavigationSheetWidth;
  if (plainroot_ui_context_show_sheet_v1(
          context_, navigation_sheet_, PLAINROOT_UI_SHEET_START, &options,
          navigation_sheet_dismissed, this) != PLAINROOT_UI_RESULT_OK) {
    set_status(_("Unable to update file navigation."));
    return;
  }
  navigation_sheet_open_ = true;
}

void EditorUi::dismiss_file_navigation(bool immediately) {
  if (!navigation_sheet_open_ || context_ == nullptr) return;
  const auto result = immediately
      ? plainroot_ui_context_dismiss_modal_immediately_v1(context_)
      : plainroot_ui_context_dismiss_modal_v1(context_);
  if (result != PLAINROOT_UI_RESULT_OK)
    set_status(_("Unable to update file navigation."));
}

void EditorUi::close_file_navigation_after_selection(bool focus_editor) {
  if (!compact_layout_ || !navigation_sheet_open_) return;
  focus_editor_after_navigation_sheet_close_ = focus_editor;
  dismiss_file_navigation();
}

void EditorUi::navigation_sheet_dismissed(void* user_data, std::uint32_t reason) {
  (void)reason;
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr) return;
  self->navigation_sheet_open_ = false;
  if (self->focus_editor_after_navigation_sheet_close_) {
    self->focus_editor_after_navigation_sheet_close_ = false;
    if (self->text_area_ != nullptr)
      (void)plainroot_ui_widget_accessibility_perform_action_v1(
          self->text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
  }
  if (self->window_ != nullptr)
    (void)plainroot_toolkit_window_request_redraw(self->window_);
}

}  // namespace plainroot::editor
