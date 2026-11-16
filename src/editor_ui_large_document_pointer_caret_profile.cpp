#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/ui/theme.h>
#include <plainroot/ui/widgets.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>

namespace plainroot::editor {

void EditorUi::update_large_document_pointer_caret_profile(
    OpenDocument &opened, prototype::LargeDocumentSession &session) {
  using Phase = LargeLineWindowProfilePhase;
  const auto fail = [this, &opened](const char *reason) {
    opened.profile_line_window_phase = Phase::failed;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-pointer-caret success=0 reason=%s\n",
                 reason);
    if (application_ != nullptr)
      plainroot_toolkit_application_quit(application_);
  };
  if (opened.profile_line_window_phase != Phase::waiting_for_pointer_caret ||
      &opened != active_open_document_ || text_area_ == nullptr ||
      !prototype::large_document_profile_line_windows_seek_pointer_input()) {
    fail("profile_state_invalid");
    return;
  }

  if (!opened.profile_line_window_pointer_caret_dispatched) {
    if (window_ == nullptr || context_ == nullptr) {
      fail("text_area_pointer_layout_unavailable");
      return;
    }
    plainroot_ui_rect_v1 content_bounds{};
    content_bounds.struct_size = sizeof(content_bounds);
    if (plainroot_toolkit_window_get_content_bounds_v1(
            window_, &content_bounds) != PLAINROOT_TOOLKIT_RESULT_OK ||
        content_bounds.width <= 0.0F || content_bounds.height <= 0.0F ||
        plainroot_ui_context_layout_v1(context_, &content_bounds) !=
            PLAINROOT_UI_RESULT_OK) {
      fail("text_area_pointer_layout_unavailable");
      return;
    }

    uint8_t text_area_visible = 0;
    if (plainroot_ui_widget_get_visible_v1(text_area_, &text_area_visible) !=
            PLAINROOT_UI_RESULT_OK ||
        text_area_visible == 0) {
      fail("text_area_not_visible");
      return;
    }

    std::size_t previous_anchor = 0;
    std::uint32_t previous_anchor_affinity =
        prototype::kCaretAffinityLeading;
    std::uint32_t previous_cursor_affinity =
        prototype::kCaretAffinityLeading;
    if (plainroot_ui_text_area_get_selection_v2(
            text_area_, &previous_anchor,
            &opened.profile_line_window_pointer_previous_local_cursor,
            &previous_anchor_affinity,
            &previous_cursor_affinity) != PLAINROOT_UI_RESULT_OK ||
        previous_anchor !=
            opened.profile_line_window_pointer_previous_local_cursor) {
      fail("text_area_pointer_initial_selection_unavailable");
      return;
    }

    plainroot_ui_rect_v1 bounds{};
    bounds.struct_size = sizeof(bounds);
    if (plainroot_ui_widget_bounds_v1(text_area_, &bounds) !=
            PLAINROOT_UI_RESULT_OK ||
        !std::isfinite(bounds.x) || !std::isfinite(bounds.y) ||
        !std::isfinite(bounds.width) || !std::isfinite(bounds.height) ||
        bounds.width <= 20.0F || bounds.height <= 0.0F) {
      fail("text_area_pointer_bounds_unavailable");
      return;
    }

    plainroot_ui_theme_v5 theme{};
    theme.struct_size = sizeof(theme);
    if (plainroot_ui_theme_default_v5(PLAINROOT_UI_THEME_DARK, &theme) !=
        PLAINROOT_UI_RESULT_OK) {
      fail("text_area_pointer_metrics_unavailable");
      return;
    }
    const float font_size = theme.base.base.base.base.font_size;
    const float line_height = font_size * theme.base.base.base.base.line_height;
    const float top_spacing = theme.base.base.base.base.spacing;
    const float pointer_x = bounds.x + bounds.width * 0.5F;
    const float pointer_y = bounds.y + top_spacing + line_height * 1.5F;
    if (!std::isfinite(pointer_x) || !std::isfinite(pointer_y) ||
        pointer_y <= bounds.y || pointer_y >= bounds.y + bounds.height) {
      fail("text_area_pointer_target_outside_bounds");
      return;
    }

    if (prototype::
            large_document_profile_line_windows_compositor_pointer_input()) {
      if (!opened.profile_line_window_pointer_caret_external_ready_reported) {
        opened.profile_line_window_pointer_caret_external_ready_reported = true;
        std::fprintf(stderr,
                     "plainroot-editor-large-profile "
                     "op=line-window-pointer-caret "
                     "compositor-pointer-ready local_x=%.2f local_y=%.2f "
                     "bounds_x=%.2f bounds_y=%.2f bounds_width=%.2f "
                     "bounds_height=%.2f\n",
                     pointer_x, pointer_y, bounds.x, bounds.y, bounds.width,
                     bounds.height);
      }
      return;
    }

    opened.profile_line_window_action_started_at =
        prototype::LargeDocumentProfileClock::now();
    opened.profile_line_window_action_started_monotonic_ns =
        prototype::large_document_profile_monotonic_ns();
    opened.profile_line_window_presentation_baseline =
        opened.profile_line_window_require_presentations && window_ != nullptr
            ? plainroot_toolkit_window_last_frame_sequence_v1(window_)
            : 0;

    plainroot_ui_event_v1 event{};
    event.struct_size = sizeof(event);
    event.type = PLAINROOT_UI_EVENT_POINTER_DOWN;
    event.x = pointer_x;
    event.y = pointer_y;
    uint8_t handled = 0;
    auto event_result =
        plainroot_ui_context_handle_event_v2(context_, &event, &handled);
    if (event_result == PLAINROOT_UI_RESULT_OK) {
      event.type = PLAINROOT_UI_EVENT_POINTER_UP;
      event_result =
          plainroot_ui_context_handle_event_v2(context_, &event, &handled);
    }
    if (event_result != PLAINROOT_UI_RESULT_OK) {
      fail("text_area_pointer_event_failed");
      return;
    }
    opened.profile_line_window_pointer_caret_dispatched = true;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-pointer-caret action=pointer-click "
                 "x=%.2f y=%.2f bounds_y=%.2f bounds_height=%.2f\n",
                 pointer_x, pointer_y, bounds.y, bounds.height);
  }

  if (session.viewport_pending() || session.operation_pending())
    return;

  prototype::LineWindowSeekInfo info{};
  prototype::DocumentSelection selection{};
  std::size_t local_anchor = 0;
  std::size_t local_cursor = 0;
  std::uint32_t anchor_affinity = prototype::kCaretAffinityLeading;
  std::uint32_t cursor_affinity = prototype::kCaretAffinityLeading;
  const bool info_ready = session.line_window_seek_info(&info);
  const bool document_selection_ready = session.document_selection(&selection);
  const bool widget_selection_ready =
      plainroot_ui_text_area_get_selection_v2(
          text_area_, &local_anchor, &local_cursor, &anchor_affinity,
          &cursor_affinity) == PLAINROOT_UI_RESULT_OK;
  const bool window_end_valid =
      info.window_length <=
      std::numeric_limits<std::uint64_t>::max() - info.window_offset;
  const std::uint64_t window_end =
      window_end_valid ? info.window_offset + info.window_length : 0;
  const bool document_offset_valid =
      selection.cursor >= opened.profile_line_window_seek_document_base &&
      selection.cursor - opened.profile_line_window_seek_document_base ==
          info.cursor_offset;
  const bool target_line_hit =
      session.line_window_active_at(opened.profile_line_window_row_start) &&
      info.line_number == opened.profile_line_window_seek_line &&
      info.window_offset >
          opened.profile_line_window_seek_previous_window_end &&
      info.window_length != 0 && window_end_valid &&
      info.cursor_offset >= info.window_offset &&
      info.cursor_offset <= window_end && document_offset_valid &&
      selection.anchor == selection.cursor && widget_selection_ready &&
      local_anchor == local_cursor &&
      local_cursor !=
          opened.profile_line_window_pointer_previous_local_cursor;
  if (!info_ready || !document_selection_ready || !target_line_hit) {
    std::fprintf(
        stderr,
        "plainroot-editor-large-profile "
        "op=line-window-pointer-caret state="
        "info=%u document_selection=%u widget_selection=%u "
        "target_line_hit=%u line=%llu expected_line=%llu "
        "window_offset=%llu window_length=%llu cursor_offset=%llu "
        "document_cursor=%llu document_base=%llu local_cursor=%zu "
        "previous_window_end=%llu\n",
        info_ready ? 1U : 0U, document_selection_ready ? 1U : 0U,
        widget_selection_ready ? 1U : 0U, target_line_hit ? 1U : 0U,
        static_cast<unsigned long long>(info.line_number),
        static_cast<unsigned long long>(opened.profile_line_window_seek_line),
        static_cast<unsigned long long>(info.window_offset),
        static_cast<unsigned long long>(info.window_length),
        static_cast<unsigned long long>(info.cursor_offset),
        static_cast<unsigned long long>(selection.cursor),
        static_cast<unsigned long long>(
            opened.profile_line_window_seek_document_base),
        local_cursor,
        static_cast<unsigned long long>(
            opened.profile_line_window_seek_previous_window_end));
    fail("pointer_caret_did_not_map_to_remote_long_line");
    return;
  }

  if (begin_large_document_line_window_presentation(opened, "pointer-caret"))
    return;
  if (opened.profile_line_window_action_started_at.has_value()) {
    const double elapsed_ms = std::chrono::duration<double, std::milli>(
                                  prototype::LargeDocumentProfileClock::now() -
                                  *opened.profile_line_window_action_started_at)
                                  .count();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile step=pointer-caret success=1 "
                 "input=%s elapsed_ms=%.3f text_bytes=%zu "
                 "document_offset=%llu line_offset=%llu local_cursor=%zu\n",
                 prototype::
                         large_document_profile_line_windows_compositor_pointer_input()
                     ? "compositor-virtual-pointer"
                     : "ui-synthetic-pointer",
                 elapsed_ms, session.viewport_text().size(),
                 static_cast<unsigned long long>(selection.cursor),
                 static_cast<unsigned long long>(info.cursor_offset),
                 local_cursor);
    opened.profile_line_window_action_started_at.reset();
  }
  const char *seek_input =
      prototype::large_document_profile_line_windows_seek_compositor_input()
          ? "compositor"
          : "pointer";
  if (prototype::large_document_profile_line_windows_pointer_drag()) {
    opened.profile_line_window_pointer_drag_external_ready_reported = false;
    opened.profile_line_window_pointer_drag_external_down = false;
    opened.profile_line_window_pointer_drag_dispatched = false;
    opened.profile_line_window_phase = Phase::waiting_for_pointer_drag;
    update_large_document_pointer_drag_profile(opened, session);
    return;
  }
  complete_large_document_line_seek_profile(opened, session, seek_input);
}

} // namespace plainroot::editor
