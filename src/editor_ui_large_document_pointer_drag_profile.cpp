#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/ui/theme.h>
#include <plainroot/ui/widgets.h>

#include <cmath>
#include <cstdio>
#include <limits>

namespace plainroot::editor {

void EditorUi::update_large_document_pointer_drag_profile(
    OpenDocument &opened, prototype::LargeDocumentSession &session) {
  using Phase = LargeLineWindowProfilePhase;
  const auto fail = [this, &opened](const char *reason) {
    opened.profile_line_window_phase = Phase::failed;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-pointer-drag success=0 reason=%s\n",
                 reason);
    if (application_ != nullptr)
      plainroot_toolkit_application_quit(application_);
  };
  if (!prototype::large_document_profile_line_windows_pointer_drag() ||
      opened.profile_line_window_phase != Phase::waiting_for_pointer_drag ||
      &opened != active_open_document_ || text_area_ == nullptr) {
    fail("profile_state_invalid");
    return;
  }

  if (!opened.profile_line_window_pointer_drag_external_ready_reported) {
    prototype::LineWindowSeekInfo info{};
    prototype::DocumentSelection selection{};
    if (!session.line_window_seek_info(&info) ||
        !session.document_selection(&selection) || info.window_length == 0 ||
        selection.anchor != selection.cursor ||
        selection.cursor < info.cursor_offset ||
        info.window_length >
            std::numeric_limits<std::uint64_t>::max() - info.window_offset) {
      fail("pointer_drag_initial_state_unavailable");
      return;
    }
    const std::uint64_t document_base = selection.cursor - info.cursor_offset;
    const std::uint64_t previous_window_end =
        info.window_offset + info.window_length;
    if (previous_window_end >
        std::numeric_limits<std::uint64_t>::max() - document_base) {
      fail("pointer_drag_document_offset_overflow");
      return;
    }

    if (session.viewport_pending() || session.operation_pending())
      return;

    if (window_ == nullptr || context_ == nullptr) {
      fail("pointer_drag_layout_unavailable");
      return;
    }
    plainroot_ui_rect_v1 content_bounds{};
    content_bounds.struct_size = sizeof(content_bounds);
    if (plainroot_toolkit_window_get_content_bounds_v1(
            window_, &content_bounds) != PLAINROOT_TOOLKIT_RESULT_OK ||
        content_bounds.width <= 0.0F || content_bounds.height <= 0.0F ||
        plainroot_ui_context_layout_v1(context_, &content_bounds) !=
            PLAINROOT_UI_RESULT_OK) {
      fail("pointer_drag_layout_unavailable");
      return;
    }
    plainroot_ui_rect_v1 bounds{};
    bounds.struct_size = sizeof(bounds);
    if (plainroot_ui_widget_bounds_v1(text_area_, &bounds) !=
            PLAINROOT_UI_RESULT_OK ||
        !std::isfinite(bounds.x) || !std::isfinite(bounds.y) ||
        !std::isfinite(bounds.width) || !std::isfinite(bounds.height) ||
        bounds.width <= 20.0F || bounds.height <= 0.0F) {
      fail("pointer_drag_text_area_bounds_unavailable");
      return;
    }
    plainroot_ui_theme_v5 theme{};
    theme.struct_size = sizeof(theme);
    if (plainroot_ui_theme_default_v5(PLAINROOT_UI_THEME_DARK, &theme) !=
        PLAINROOT_UI_RESULT_OK) {
      fail("pointer_drag_metrics_unavailable");
      return;
    }

    const auto &base_theme = theme.base.base.base.base;
    const float line_height = base_theme.font_size * base_theme.line_height;
    const float start_x = bounds.x + bounds.width * 0.5F;
    const float start_y = bounds.y + base_theme.spacing + line_height * 1.5F;
    const std::size_t local_cursor = session.selection().cursor;
    const bool paragraph_rtl = session.paragraph_is_rtl_at(
        local_cursor, text_direction_ == PLAINROOT_UI_TEXT_RTL);
    const float target_x =
        paragraph_rtl ? bounds.x - 1.0F : bounds.x + bounds.width + 1.0F;
    const float target_y = start_y;
    if (!std::isfinite(start_x) || !std::isfinite(start_y) ||
        !std::isfinite(target_x) || !std::isfinite(target_y) ||
        start_y <= bounds.y || start_y >= bounds.y + bounds.height ||
        (paragraph_rtl ? target_x >= bounds.x
                       : target_x <= bounds.x + bounds.width)) {
      fail("pointer_drag_target_invalid");
      return;
    }

    opened.profile_line_window_pointer_drag_line = info.line_number;
    opened.profile_line_window_pointer_drag_document_base = document_base;
    opened.profile_line_window_pointer_drag_anchor = selection.cursor;
    opened.profile_line_window_pointer_drag_previous_window_end =
        previous_window_end;
    opened.profile_line_window_pointer_drag_anchor_captured = false;

    if (prototype::
            large_document_profile_line_windows_compositor_pointer_input()) {
      opened.profile_line_window_pointer_drag_external_ready_reported = true;
      std::fprintf(
          stderr,
          "plainroot-editor-large-profile "
          "op=line-window-pointer-drag "
          "compositor-pointer-drag-ready start_x=%.2f "
          "start_y=%.2f target_x=%.2f target_y=%.2f "
          "bounds_x=%.2f bounds_y=%.2f bounds_width=%.2f "
          "bounds_height=%.2f line=%llu anchor=%llu "
          "window_end=%llu direction=forward\n",
          start_x, start_y, target_x, target_y, bounds.x, bounds.y,
          bounds.width, bounds.height,
          static_cast<unsigned long long>(info.line_number),
          static_cast<unsigned long long>(selection.cursor),
          static_cast<unsigned long long>(
              opened.profile_line_window_pointer_drag_previous_window_end));
      return;
    }

    plainroot_ui_event_v1 event{};
    event.struct_size = sizeof(event);
    event.type = PLAINROOT_UI_EVENT_POINTER_DOWN;
    event.x = start_x;
    event.y = start_y;
    uint8_t handled = 0;
    auto result =
        plainroot_ui_context_handle_event_v2(context_, &event, &handled);
    if (result == PLAINROOT_UI_RESULT_OK) {
      event.type = PLAINROOT_UI_EVENT_POINTER_MOVE;
      event.x = target_x;
      event.y = target_y;
      result = plainroot_ui_context_handle_event_v2(context_, &event, &handled);
    }
    if (result == PLAINROOT_UI_RESULT_OK) {
      event.type = PLAINROOT_UI_EVENT_POINTER_UP;
      result = plainroot_ui_context_handle_event_v2(context_, &event, &handled);
    }
    if (result != PLAINROOT_UI_RESULT_OK) {
      fail("pointer_drag_event_failed");
      return;
    }
    opened.profile_line_window_pointer_drag_external_ready_reported = true;
  }

  if (!opened.profile_line_window_pointer_drag_dispatched ||
      session.viewport_pending() || session.operation_pending())
    return;

  prototype::DocumentSelection dragged_selection{};
  prototype::LineWindowSeekInfo dragged_info{};
  const bool selection_available =
      session.document_selection(&dragged_selection);
  const bool info_available = session.line_window_seek_info(&dragged_info);
  const std::uint64_t previous_window_end =
      opened.profile_line_window_pointer_drag_document_base +
      opened.profile_line_window_pointer_drag_previous_window_end;
  const bool selection_extends = session.selection_extends_past_viewport();
  const bool valid =
      selection_available && info_available &&
      opened.profile_line_window_pointer_drag_anchor_captured &&
      dragged_info.line_number ==
          opened.profile_line_window_pointer_drag_line &&
      dragged_selection.anchor ==
          opened.profile_line_window_pointer_drag_anchor &&
      dragged_selection.cursor > previous_window_end &&
      dragged_info.window_length != 0 &&
      dragged_info.window_length <= std::numeric_limits<std::uint64_t>::max() -
                                        dragged_info.window_offset &&
      dragged_info.window_offset + dragged_info.window_length >
          opened.profile_line_window_pointer_drag_previous_window_end &&
      dragged_selection.cursor >=
          opened.profile_line_window_pointer_drag_document_base &&
      dragged_selection.cursor -
              opened.profile_line_window_pointer_drag_document_base ==
          dragged_info.cursor_offset &&
      selection_extends;
  if (!valid) {
    std::fprintf(
        stderr,
        "plainroot-editor-large-profile "
        "op=line-window-pointer-drag validation "
        "selection_available=%u info_available=%u line=%llu expected_line=%llu "
        "anchor=%llu expected_anchor=%llu cursor=%llu previous_end=%llu "
        "window_offset=%llu window_length=%llu cursor_offset=%llu "
        "selection_extends=%u\n",
        selection_available ? 1U : 0U, info_available ? 1U : 0U,
        static_cast<unsigned long long>(dragged_info.line_number),
        static_cast<unsigned long long>(
            opened.profile_line_window_pointer_drag_line),
        static_cast<unsigned long long>(dragged_selection.anchor),
        static_cast<unsigned long long>(
            opened.profile_line_window_pointer_drag_anchor),
        static_cast<unsigned long long>(dragged_selection.cursor),
        static_cast<unsigned long long>(previous_window_end),
        static_cast<unsigned long long>(dragged_info.window_offset),
        static_cast<unsigned long long>(dragged_info.window_length),
        static_cast<unsigned long long>(dragged_info.cursor_offset),
        selection_extends ? 1U : 0U);
    fail("pointer_drag_did_not_extend_across_window");
    return;
  }

  if (begin_large_document_line_window_presentation(opened, "pointer-drag"))
    return;

  double elapsed_ms = 0.0;
  if (opened.profile_line_window_action_started_at.has_value()) {
    elapsed_ms = std::chrono::duration<double, std::milli>(
                     prototype::LargeDocumentProfileClock::now() -
                     *opened.profile_line_window_action_started_at)
                     .count();
    opened.profile_line_window_action_started_at.reset();
  }
  std::fprintf(
      stderr,
      "plainroot-editor-large-profile "
      "op=line-window-pointer-drag success=1 input=%s "
      "elapsed_ms=%.3f anchor=%llu cursor=%llu "
      "previous_window_end=%llu window_offset=%llu "
      "window_length=%llu\n",
      prototype::large_document_profile_line_windows_compositor_pointer_input()
          ? "compositor-virtual-pointer"
          : "ui-synthetic-pointer",
      elapsed_ms, static_cast<unsigned long long>(dragged_selection.anchor),
      static_cast<unsigned long long>(dragged_selection.cursor),
      static_cast<unsigned long long>(
          opened.profile_line_window_pointer_drag_document_base +
          opened.profile_line_window_pointer_drag_previous_window_end),
      static_cast<unsigned long long>(dragged_info.window_offset),
      static_cast<unsigned long long>(dragged_info.window_length));
  complete_large_document_line_seek_profile(opened, session, "compositor");
}

} // namespace plainroot::editor
