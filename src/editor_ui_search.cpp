#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/theme.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

std::uint32_t length(const char* text) {
  return static_cast<std::uint32_t>(std::string_view(text).size());
}

bool read_field(plainroot_ui_widget* widget, std::string* output) {
  const char* text = nullptr;
  std::uint32_t text_length = 0;
  if (widget == nullptr || output == nullptr ||
      plainroot_ui_text_field_get_text_v1(widget, &text, &text_length) !=
          PLAINROOT_UI_RESULT_OK)
    return false;
  output->assign(text, text_length);
  return true;
}

}  // namespace

bool EditorUi::build_find_panel(std::string* error) {
  find_panel_ = plainroot_ui_padding_create_v1(
      context_, 12.0F, 8.0F, 12.0F, 8.0F, 0.0F);
  auto* content = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 4.0F, 0.0F);
  auto* find_row = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_HORIZONTAL, 4.0F, 0.0F);
  const char* find_placeholder = _("Find text");
  const char* replace_placeholder = _("Replace with");
  find_field_ = plainroot_ui_text_field_create_v1(
      context_, "", 0, find_placeholder, length(find_placeholder), 1024,
      1.0F, nullptr, nullptr);
  replace_field_ = plainroot_ui_text_field_create_v1(
      context_, "", 0, replace_placeholder, length(replace_placeholder),
      1024, 1.0F, nullptr, nullptr);
  auto* actions = plainroot_ui_wrap_create_v1(context_, 8.0F, 8.0F, 0.0F);
  const char* next_label = _("Find Next");
  find_next_button_ = plainroot_ui_icon_button_create_v1(
      context_, PLAINROOT_UI_ICON_ARROW_DOWN, next_label, length(next_label), 0.0F,
      button_activated, this);
  replace_current_button_ = plainroot_ui_button_create_v1(
      context_, _("Replace"), length(_("Replace")), 0.0F,
      button_activated, this);
  replace_all_button_ = plainroot_ui_button_create_v1(
      context_, _("Replace All"), length(_("Replace All")), 0.0F,
      button_activated, this);
  find_cancel_search_button_ = plainroot_ui_button_create_v1(
      context_, _("Cancel Search"), length(_("Cancel Search")), 0.0F,
      button_activated, this);
  const char* close_label = _("Close Find and Replace");
  find_close_button_ = plainroot_ui_icon_button_create_v1(
      context_, PLAINROOT_UI_ICON_CLOSE, close_label, length(close_label), 0.0F,
      button_activated, this);
  if (find_panel_ == nullptr || content == nullptr || find_row == nullptr ||
      find_field_ == nullptr ||
      replace_field_ == nullptr || actions == nullptr ||
      find_next_button_ == nullptr || replace_current_button_ == nullptr ||
      replace_all_button_ == nullptr || find_cancel_search_button_ == nullptr ||
      find_close_button_ == nullptr ||
      !append(editor_area_, find_panel_, error) ||
      !append(find_panel_, content, error) ||
      !append(content, find_row, error) ||
      !append(find_row, find_field_, error) ||
      !append(find_row, find_next_button_, error) ||
      !append(find_row, find_close_button_, error) ||
      !append(content, replace_field_, error) ||
      !append(content, actions, error) ||
      !append(actions, replace_current_button_, error) ||
      !append(actions, replace_all_button_, error) ||
      !append(actions, find_cancel_search_button_, error))
    return false;
  if (plainroot_ui_widget_set_accessible_name_v1(
          find_field_, _("Find text"), length(_("Find text"))) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_accessible_name_v1(
          replace_field_, _("Replace with"), length(_("Replace with"))) !=
          PLAINROOT_UI_RESULT_OK) {
    if (error != nullptr) *error = _("Unable to create the search controls.");
    return false;
  }
  (void)plainroot_ui_widget_set_surface_color_role_v1(
      find_panel_, PLAINROOT_UI_COLOR_SURFACE_CONTAINER_V3);
  (void)plainroot_ui_widget_set_corner_radius_v1(find_panel_, 12.0F);
  (void)plainroot_ui_widget_set_accessible_name_v1(
      find_panel_, _("Find and Replace"), length(_("Find and Replace")));
  (void)plainroot_ui_widget_set_tooltip_v1(find_next_button_, next_label,
                                          length(next_label));
  (void)plainroot_ui_widget_set_tooltip_v1(find_close_button_, close_label,
                                          length(close_label));
  (void)plainroot_ui_button_set_style_v1(
      replace_current_button_, PLAINROOT_UI_BUTTON_STYLE_TEXT);
  (void)plainroot_ui_button_set_style_v1(
      replace_all_button_, PLAINROOT_UI_BUTTON_STYLE_TEXT);
  (void)plainroot_ui_text_field_set_submit_callback_v1(
      find_field_, [](void* data, plainroot_ui_widget*) {
        static_cast<EditorUi*>(data)->find_next();
      }, this);
  (void)plainroot_ui_widget_set_visible_v1(find_cancel_search_button_, 0);
  (void)plainroot_ui_widget_set_visible_v1(find_panel_, 0);
  return true;
}

void EditorUi::dismiss_find_panel(bool restore_focus) {
  std::uint8_t visible = 0;
  if (find_panel_ == nullptr ||
      plainroot_ui_widget_get_visible_v1(find_panel_, &visible) !=
          PLAINROOT_UI_RESULT_OK || visible == 0)
    return;
  cancel_large_document_search();
  (void)plainroot_ui_widget_set_visible_v1(find_panel_, 0);
  if (restore_focus && document_ != nullptr)
    (void)plainroot_ui_widget_accessibility_perform_action_v1(
        text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
  if (window_ != nullptr)
    (void)plainroot_toolkit_window_request_redraw(window_);
}

void EditorUi::cancel_large_document_search() {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  auto* session = active_large_document();
  auto* opened = active_open_document_;
  if (session != nullptr && opened != nullptr &&
      session->cancel_find_next()) {
    opened->large_search_cancel_requested = true;
    (void)plainroot_ui_widget_set_enabled_v1(find_cancel_search_button_, 0);
    set_status(_("Cancelling search..."));
  } else if (session != nullptr) {
    (void)plainroot_ui_widget_set_visible_v1(find_cancel_search_button_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(find_cancel_search_button_, 0);
  }
#endif
}

void EditorUi::show_find_panel() {
  if (document_ == nullptr || text_area_ == nullptr) {
    set_status(_("No file is open."));
    return;
  }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  const bool large_document = current_document_is_large();
  const bool operation_pending = current_large_document_busy();
  (void)plainroot_ui_widget_set_enabled_v1(find_next_button_,
                                           operation_pending ? 0 : 1);
  (void)plainroot_ui_widget_set_enabled_v1(replace_field_,
                                           operation_pending ? 0 : 1);
  (void)plainroot_ui_widget_set_enabled_v1(replace_current_button_,
                                           operation_pending ? 0 : 1);
  auto *large_session = active_large_document();
  (void)plainroot_ui_widget_set_enabled_v1(replace_all_button_,
                                           operation_pending ? 0 : 1);
  const bool search_pending =
      large_document && large_session != nullptr &&
      large_session->search_cancellable();
  (void)plainroot_ui_widget_set_visible_v1(find_cancel_search_button_,
                                           search_pending ? 1 : 0);
  (void)plainroot_ui_widget_set_enabled_v1(
      find_cancel_search_button_,
      search_pending && active_open_document_ != nullptr &&
              !active_open_document_->large_search_cancel_requested
          ? 1
          : 0);
#endif
  if (plainroot_ui_widget_set_visible_v1(find_panel_, 1) !=
      PLAINROOT_UI_RESULT_OK) {
    set_status(_("Unable to open find and replace."));
    return;
  }
  (void)plainroot_ui_widget_accessibility_perform_action_v1(
      find_field_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
  if (window_ != nullptr)
    (void)plainroot_toolkit_window_request_redraw(window_);
}

void EditorUi::find_next() {
  if (document_ == nullptr || text_area_ == nullptr) {
    set_status(_("No file is open."));
    return;
  }
  std::string needle;
  if (!read_field(find_field_, &needle)) {
    set_status(_("Unable to read the search text."));
    return;
  }
  if (needle.empty()) {
    set_status(_("Enter text to find."));
    return;
  }
  std::size_t anchor = 0;
  std::size_t cursor = 0;
  (void)plainroot_ui_text_area_get_selection_v1(text_area_, &anchor, &cursor);
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (auto *large = active_large_document(); large != nullptr) {
    if (large->search_pending() || large->operation_pending() ||
        large->save_pending()) {
      set_status(_("Please wait for the current file operation to finish."));
      return;
    }
    const auto result = large->find_next(needle, cursor);
    if (result != prototype::RequestStatus::queued) {
      if (result == prototype::RequestStatus::queue_full)
        set_status(_("Please wait for the current file operation to finish."));
      else
        set_status(_("Unable to display the document."));
      return;
    }
    active_open_document_->large_search_progress_percent = 0;
    active_open_document_->large_search_progress_shown = false;
    active_open_document_->large_search_cancel_requested = false;
    active_open_document_->large_search_result_loading = false;
    (void)plainroot_ui_widget_set_visible_v1(find_cancel_search_button_, 1);
    (void)plainroot_ui_widget_set_enabled_v1(find_cancel_search_button_, 1);
    (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(find_next_button_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(replace_field_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(replace_current_button_, 0);
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
#endif
  Match match;
  if (!document_->find_next(needle, cursor, &match)) {
    set_status(_("No match found."));
    return;
  }
  const Selection selection{match.start, match.end};
  document_->set_selection(selection);
  (void)plainroot_ui_text_area_set_selection_v1(
      text_area_, selection.anchor, selection.cursor);
  set_status(_("Match selected."));
}

void EditorUi::replace_current() {
  if (document_ == nullptr || text_area_ == nullptr) {
    set_status(_("No file is open."));
    return;
  }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (auto *large = active_large_document(); large != nullptr) {
    if (current_large_document_busy() ||
        active_open_document_->large_replace_state !=
            LargeReplaceState::none) {
      set_status(_("Please wait for the current file operation to finish."));
      return;
    }
    std::string needle;
    std::string replacement;
    if (!read_field(find_field_, &needle) ||
        !read_field(replace_field_, &replacement)) {
      set_status(_("Unable to read the search fields."));
      return;
    }
    if (needle.empty()) {
      set_status(_("Enter text to find."));
      return;
    }

    std::size_t anchor = 0;
    std::size_t cursor = 0;
    std::uint32_t anchor_affinity = prototype::kCaretAffinityLeading;
    std::uint32_t cursor_affinity = prototype::kCaretAffinityLeading;
    (void)plainroot_ui_text_area_get_selection_v2(
        text_area_, &anchor, &cursor, &anchor_affinity, &cursor_affinity);
    large->set_selection({anchor, cursor}, anchor_affinity, cursor_affinity);
    const auto selection = large->selection();
    const std::size_t begin = std::min(selection.anchor, selection.cursor);
    const std::size_t end = std::max(selection.anchor, selection.cursor);
    const std::string_view visible = large->viewport_text();
    if (begin != end && end <= visible.size() &&
        end - begin == needle.size() &&
        visible.substr(begin, end - begin) == needle) {
      if (!replace_large_document_selection(needle, replacement))
        set_status(_("The replacement could not be applied."));
      return;
    }

    auto *opened = active_open_document_;
    opened->large_replace_needle = std::move(needle);
    opened->large_replace_text = std::move(replacement);
    const auto result = large->find_next(opened->large_replace_needle, cursor);
    if (result != prototype::RequestStatus::queued) {
      opened->large_replace_needle.clear();
      opened->large_replace_text.clear();
      if (result == prototype::RequestStatus::queue_full)
        set_status(_("Please wait for the current file operation to finish."));
      else
        set_status(_("The replacement could not be applied."));
      return;
    }
    opened->large_search_progress_percent = 0;
    opened->large_search_progress_shown = false;
    opened->large_search_cancel_requested = false;
    opened->large_search_result_loading = false;
    (void)plainroot_ui_widget_set_visible_v1(find_cancel_search_button_, 1);
    (void)plainroot_ui_widget_set_enabled_v1(find_cancel_search_button_, 1);
    opened->large_replace_state = LargeReplaceState::finding;
    (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(find_next_button_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(replace_field_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(replace_current_button_, 0);
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
#endif
  std::string needle;
  std::string replacement;
  if (!read_field(find_field_, &needle) ||
      !read_field(replace_field_, &replacement)) {
    set_status(_("Unable to read the search fields."));
    return;
  }
  if (needle.empty()) {
    set_status(_("Enter text to find."));
    return;
  }

  std::size_t anchor = 0;
  std::size_t cursor = 0;
  (void)plainroot_ui_text_area_get_selection_v1(text_area_, &anchor, &cursor);
  std::size_t begin = std::min(anchor, cursor);
  std::size_t end = std::max(anchor, cursor);
  Match match{};
  if (end - begin != needle.size() ||
      std::string_view(document_->text()).substr(begin, end - begin) != needle) {
    if (!document_->find_next(needle, cursor, &match)) {
      set_status(_("No match found."));
      return;
    }
    begin = match.start;
    end = match.end;
  }
  const Selection next{begin + replacement.size(), begin + replacement.size()};
  if (!document_->replace_range(begin, end, replacement, next)) {
    set_status(_("The replacement could not be applied."));
    return;
  }
  sync_text_area();
  set_status(_("Text replaced."));
}

void EditorUi::replace_all() {
  if (document_ == nullptr || text_area_ == nullptr) {
    set_status(_("No file is open."));
    return;
  }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (current_document_is_large()) {
    auto *large = active_large_document();
    if (large == nullptr || current_large_document_busy() ||
        active_open_document_->large_replace_state != LargeReplaceState::none) {
      set_status(_("Please wait for the current file operation to finish."));
      return;
    }
    std::string needle;
    std::string replacement;
    if (!read_field(find_field_, &needle) ||
        !read_field(replace_field_, &replacement)) {
      set_status(_("Unable to read the search fields."));
      return;
    }
    if (needle.empty()) {
      set_status(_("Enter text to find."));
      return;
    }
    const auto result = large->replace_all(needle, replacement);
    if (result != prototype::RequestStatus::queued) {
      if (result == prototype::RequestStatus::queue_full)
        set_status(_("Please wait for the current file operation to finish."));
      else
        set_status(_("The replacements could not be applied."));
      return;
    }

    active_open_document_->large_replace_state =
        LargeReplaceState::replacing_all;
    active_open_document_->large_search_progress_percent = 0;
    active_open_document_->large_search_progress_shown = false;
    active_open_document_->large_search_cancel_requested = false;
    active_open_document_->large_search_result_loading = false;
    (void)plainroot_ui_widget_set_visible_v1(find_cancel_search_button_, 1);
    (void)plainroot_ui_widget_set_enabled_v1(find_cancel_search_button_, 1);
    (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(find_next_button_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(replace_field_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(replace_current_button_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(replace_all_button_, 0);
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
#endif
  std::string needle;
  std::string replacement;
  if (!read_field(find_field_, &needle) ||
      !read_field(replace_field_, &replacement)) {
    set_status(_("Unable to read the search fields."));
    return;
  }
  if (needle.empty()) {
    set_status(_("Enter text to find."));
    return;
  }
  std::size_t count = 0;
  const std::size_t end = document_->text().size();
  if (!document_->replace_all(needle, replacement, {end, end}, &count)) {
    set_status(_("The replacements could not be applied."));
    return;
  }
  if (count == 0) {
    set_status(_("No match found."));
    return;
  }
  sync_text_area();
  char message[128]{};
  std::snprintf(message, sizeof(message), _("Replaced %zu matches."), count);
  set_status(message);
}

void EditorUi::go_to_line() { show_go_to_line_prompt(); }

}  // namespace plainroot::editor
