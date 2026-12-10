#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/source/source.h>
#include <plainroot/ui/content.h>
#include <plainroot/ui/mdviewer.h>
#include <glib.h>

#include <algorithm>
#include <vector>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

constexpr std::size_t max_preview_bytes = 256 * 1024;
constexpr std::size_t max_highlight_bytes = 128 * 1024;
constexpr std::size_t max_color_ranges = 8192;

std::uint32_t length(std::string_view text) {
  return static_cast<std::uint32_t>(text.size());
}

std::uint32_t token_color(std::uint32_t role) {
  switch (role) {
    case PLAINROOT_SOURCE_COMMENT:
      return PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3;
    case PLAINROOT_SOURCE_KEYWORD:
    case PLAINROOT_SOURCE_DIRECTIVE:
      return PLAINROOT_UI_COLOR_PRIMARY_V3;
    case PLAINROOT_SOURCE_TYPE:
    case PLAINROOT_SOURCE_PROPERTY:
      return PLAINROOT_UI_COLOR_TERTIARY_V3;
    case PLAINROOT_SOURCE_STRING:
    case PLAINROOT_SOURCE_LITERAL:
      return PLAINROOT_UI_COLOR_SECONDARY_V3;
    default:
      return PLAINROOT_UI_COLOR_ON_SURFACE_V3;
  }
}

}  // namespace

void EditorUi::cancel_highlight() {
  if (highlight_source_ == 0) return;
  g_source_remove(highlight_source_);
  highlight_source_ = 0;
}

void EditorUi::schedule_highlight() {
  cancel_highlight();
  if (text_area_ == nullptr || !highlight_enabled_) return;
  (void)plainroot_ui_text_area_set_color_ranges_v1(text_area_, nullptr, 0);
  if (document_ == nullptr || current_document_is_large() ||
      document_->text().empty() || document_->text().size() > max_highlight_bytes)
    return;
  highlight_source_ = g_timeout_add(80, [](void* data) -> gboolean {
    auto& self = *static_cast<EditorUi*>(data);
    self.highlight_source_ = 0;
    self.apply_highlight();
    return G_SOURCE_REMOVE;
  }, this);
}

void EditorUi::apply_highlight() {
  if (!highlight_enabled_ || document_ == nullptr || current_document_is_large()) return;
  const auto& text = document_->text();
  const auto& path = document_->path();
  if (text.empty() || text.size() > max_highlight_bytes) return;
  const auto language = plainroot_source_detect_language_v1(
      path.data(), path.size(), text.data(), std::min<std::size_t>(text.size(), 256));
  if (!plainroot_source_supports_highlighting_v1(language)) return;

  std::vector<plainroot_ui_text_color_range_v1> ranges;
  const auto result = plainroot_source_highlight_v1(language, text.data(), text.size(),
      [](const plainroot_source_token_v1* token, void* data) -> int {
        auto& ranges = *static_cast<std::vector<plainroot_ui_text_color_range_v1>*>(data);
        const auto color = token_color(token->role);
        const auto end = token->offset + token->length;
        if (!ranges.empty() && ranges.back().color_role == color &&
            ranges.back().end_utf8_byte == token->offset) {
          ranges.back().end_utf8_byte = end;
          return 1;
        }
        if (ranges.size() == max_color_ranges) return 0;
        try {
          ranges.push_back({sizeof(plainroot_ui_text_color_range_v1), color, token->offset, end});
          return 1;
        } catch (const std::bad_alloc&) {
          return 0;
        }
      }, &ranges);
  if (result == PLAINROOT_SOURCE_OK && !ranges.empty()) {
    (void)plainroot_ui_text_area_set_color_ranges_v1(text_area_, ranges.data(), ranges.size());
    if (window_ != nullptr) (void)plainroot_toolkit_window_request_redraw(window_);
  }
}

void EditorUi::show_markdown_preview() {
  if (document_ == nullptr || current_document_is_large() ||
      document_->text().size() > max_preview_bytes) {
    set_status(_("Markdown preview is available for documents up to 256 KiB."));
    return;
  }
  if (markdown_preview_ != nullptr) return;
  const char* title = _("Markdown preview");
  const char* close_name = _("Close");
  const auto& text = document_->text();
  const plainroot_ui_mdviewer_options_v1 render_options{
      sizeof(render_options), PLAINROOT_UI_MDVIEWER_TABLES |
          PLAINROOT_UI_MDVIEWER_STRIKETHROUGH | PLAINROOT_UI_MDVIEWER_TASK_LISTS |
          PLAINROOT_UI_MDVIEWER_AUTO_PARAGRAPH_DIRECTION,
      0, 0, 0, nullptr, nullptr};
  plainroot_ui_widget* rendered = nullptr;
  if (plainroot_ui_mdviewer_create_v1(
          context_, text.data(), length(text), &render_options, &rendered) != PLAINROOT_UI_RESULT_OK) {
    set_status(_("Unable to open Markdown preview."));
    return;
  }
  auto* root = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL, 12, 1);
  auto* header = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_HORIZONTAL, 8, 0);
  auto* title_text = plainroot_ui_rich_text_create_v1(context_, 0, 1);
  auto* close = plainroot_ui_icon_button_create_v1(
      context_, PLAINROOT_UI_ICON_CLOSE, close_name, length(close_name), 0,
      [](void* data, plainroot_ui_widget*) {
        auto& self = *static_cast<EditorUi*>(data);
        (void)plainroot_ui_context_dismiss_modal_v1(self.context_);
        if (self.window_ != nullptr) (void)plainroot_toolkit_window_request_redraw(self.window_);
      }, this);
  auto* scroll = plainroot_ui_vertical_scroll_area_create_v1(context_, 0, 0, 1);
  const plainroot_ui_modal_options_v1 sheet{sizeof(sheet), 1, 1, 560, 580};
  // Keep each allocated subtree owned here until all attachments succeed.
  const auto destroy = [this](auto* widget) {
    if (widget != nullptr) (void)plainroot_ui_widget_destroy_subtree_v1(widget);
  };
  std::unique_ptr<plainroot_ui_widget, decltype(destroy)> root_guard(root, destroy),
      header_guard(header, destroy), title_guard(title_text, destroy), close_guard(close, destroy),
      scroll_guard(scroll, destroy), rendered_guard(rendered, destroy);
  const auto attach = [this](auto* parent, auto& child) {
    if (!append(parent, child.get(), nullptr)) return false;
    (void)child.release();
    return true;
  };
  if (title_text == nullptr || plainroot_ui_rich_text_append_v1(
          title_text, title, length(title), PLAINROOT_UI_COLOR_ON_SURFACE_V3,
          0, nullptr, 0, nullptr, nullptr) != PLAINROOT_UI_RESULT_OK ||
      !attach(root, header_guard) || !attach(header, title_guard) ||
      !attach(header, close_guard) || !attach(root, scroll_guard) ||
      !attach(scroll, rendered_guard) || plainroot_ui_scroll_area_set_keyboard_navigation_v1(scroll, 1) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_accessible_name_v1(root, title, length(title)) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_context_show_sheet_v1(context_, root, PLAINROOT_UI_SHEET_ADAPTIVE, &sheet,
          [](void* data, std::uint32_t) {
            auto& self = *static_cast<EditorUi*>(data);
            (void)plainroot_ui_widget_destroy_subtree_v1(self.markdown_preview_);
            self.markdown_preview_ = nullptr;
          }, this) != PLAINROOT_UI_RESULT_OK) {
    set_status(_("Unable to open Markdown preview."));
    return;
  }
  markdown_preview_ = root_guard.release();
  if (window_ != nullptr) (void)plainroot_toolkit_window_request_redraw(window_);
}

}  // namespace plainroot::editor
