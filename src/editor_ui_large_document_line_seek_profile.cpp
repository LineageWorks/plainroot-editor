#include "editor_ui.hpp"
#include "large_document_grapheme.hpp"
#include "large_document_profile.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace plainroot::editor {
namespace {

const prototype::ViewLine *line_seek_model_line(
    const prototype::LargeDocumentSession &session) {
  prototype::LineWindowSeekInfo info;
  if (!session.line_window_seek_info(&info))
    return nullptr;
  const auto &lines = session.viewport_lines();
  const auto found = std::find_if(
      lines.begin(), lines.end(), [&info](const prototype::ViewLine &line) {
        return line.windowed && line.line_number == info.line_number;
      });
  return found == lines.end() ? nullptr : &*found;
}

bool line_seek_slider_state(plainroot_ui_widget *slider, uint8_t *visible,
                            double *value, const char **failure) {
  if (failure != nullptr) *failure = "slider_unavailable";
  if (slider == nullptr || visible == nullptr || value == nullptr ||
      plainroot_ui_widget_get_visible_v1(slider, visible) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_slider_get_value_v1(slider, value) !=
          PLAINROOT_UI_RESULT_OK)
    return false;
  if (failure != nullptr) *failure = "accessibility_query_failed";
  plainroot_ui_accessibility_info_v1 accessibility{};
  accessibility.struct_size = sizeof(accessibility);
  if (plainroot_ui_widget_accessibility_v1(slider, &accessibility) !=
      PLAINROOT_UI_RESULT_OK)
    return false;
  if (failure != nullptr) *failure = "accessibility_name_missing";
  if (accessibility.name_utf8 == nullptr || accessibility.name_length == 0)
    return false;
  if (failure != nullptr) *failure = "accessibility_value_missing";
  if (accessibility.has_value == 0) return false;
  if (failure != nullptr) *failure = "accessibility_value_mismatch";
  if (!std::isfinite(accessibility.value) ||
      std::abs(static_cast<double>(accessibility.value) - *value) > 1e-6)
    return false;
  if (failure != nullptr) *failure = nullptr;
  return true;
}

bool nearest_line_caret_offset(
    const prototype::LargeDocumentSession &session,
    const prototype::LineWindowSeekInfo &info, std::uint64_t requested_offset,
    std::uint64_t *caret_offset) {
  if (caret_offset == nullptr) return false;
  const auto &lines = session.viewport_lines();
  const auto line = std::find_if(
      lines.begin(), lines.end(), [&info](const prototype::ViewLine &candidate) {
        return candidate.line_number == info.line_number &&
               candidate.windowed;
      });
  if (line == lines.end() || requested_offset < line->window_offset ||
      requested_offset - line->window_offset > line->utf8.size())
    return false;

  std::size_t local_boundary = 0;
  const auto local_offset = static_cast<std::size_t>(
      requested_offset - line->window_offset);
  if (!prototype::detail::nearest_grapheme_boundary(
          line->utf8, local_offset, &local_boundary) ||
      local_boundary > std::numeric_limits<std::uint64_t>::max() -
                           line->window_offset)
    return false;
  *caret_offset = line->window_offset + local_boundary;
  return true;
}

}  // namespace

void EditorUi::update_large_document_line_seek_profile(
    OpenDocument &opened, prototype::LargeDocumentSession &session) {
  using Phase = LargeLineWindowProfilePhase;
  const bool pointer_input =
      prototype::large_document_profile_line_windows_seek_pointer_input();
  const bool compositor_pointer_input =
      prototype::large_document_profile_line_windows_seek_compositor_input();
  const char *input_name = compositor_pointer_input
                               ? "compositor"
                               : pointer_input ? "pointer" : "keyboard";
  const auto fail = [this, &opened, input_name](const char *reason) {
    opened.profile_line_window_phase = Phase::failed;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-slider-profile success=0 input=%s "
                 "reason=%s\n",
                 input_name, reason);
    if (application_ != nullptr)
      plainroot_toolkit_application_quit(application_);
  };
  if (!opened.profile_line_window_seek_enabled ||
      &opened != active_open_document_ || large_document_line_seek_slider_ ==
                                             nullptr) {
    fail("slider_unavailable");
    return;
  }
  if (opened.profile_line_window_phase == Phase::waiting_for_pointer_caret) {
    update_large_document_pointer_caret_profile(opened, session);
    return;
  }
  if (opened.profile_line_window_phase == Phase::waiting_for_pointer_drag) {
    update_large_document_pointer_drag_profile(opened, session);
    return;
  }

  if (opened.profile_line_window_phase ==
      Phase::waiting_for_post_edit_source_bidi) {
    const auto *view_line = line_seek_model_line(session);
    const bool source_bidi_ready =
        view_line != nullptr && view_line->source_bidi_window_resolved &&
        !view_line->source_bidi_visual_runs.empty() &&
        opened.profile_line_window_source_bidi_summary_installed;
    if (!source_bidi_ready) {
      if (!session.source_bidi_refinement_pending()) {
        std::fprintf(stderr,
                     "plainroot-editor-large-profile "
                     "op=line-window-key-profile "
                     "step=post-edit-source-bidi-ready success=0 "
                     "reason=refinement_not_pending line_found=%u "
                     "resolved=%u visual_runs=%zu summary_installed=%u\n",
                     view_line != nullptr ? 1U : 0U,
                     view_line != nullptr &&
                             view_line->source_bidi_window_resolved
                         ? 1U
                         : 0U,
                     view_line != nullptr
                         ? view_line->source_bidi_visual_runs.size()
                         : 0U,
                     opened.profile_line_window_source_bidi_summary_installed
                         ? 1U
                         : 0U);
        fail("post_edit_source_bidi_refinement_not_pending");
      }
      return;
    }

    const double elapsed_ms =
        opened.profile_line_window_post_edit_source_bidi_started_at.has_value()
        ? std::chrono::duration<double, std::milli>(
                  prototype::LargeDocumentProfileClock::now() -
                  *opened.profile_line_window_post_edit_source_bidi_started_at)
                  .count()
            : 0.0;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile "
                 "step=post-edit-source-bidi-ready success=1 "
                 "elapsed_ms=%.3f text_bytes=%zu visual_runs=%zu "
                 "summary_installed=1 global_navigation=%u\n",
                 elapsed_ms, session.viewport_text().size(),
                 view_line->source_bidi_visual_runs.size(),
                 view_line->source_bidi_global_navigation_resolved ? 1U : 0U);
    if (opened.profile_line_window_require_presentations) {
      if (opened.profile_line_window_presentation_step !=
          "post-edit-source-bidi-refined") {
        opened.profile_line_window_presentation_baseline = window_ != nullptr
            ? plainroot_toolkit_window_last_frame_sequence_v1(window_)
            : 0;
        opened.profile_line_window_action_started_monotonic_ns =
            prototype::large_document_profile_monotonic_ns();
      }
      if (begin_large_document_line_window_presentation(
              opened, "post-edit-source-bidi-refined"))
        return;
    }
    opened.profile_line_window_post_edit_source_bidi_started_at.reset();
    if (pointer_input) {
      opened.profile_line_window_phase = Phase::waiting_for_pointer_caret;
      opened.profile_line_window_pointer_caret_dispatched = false;
      update_large_document_pointer_caret_profile(opened, session);
    } else {
      complete_large_document_line_seek_profile(opened, session, input_name);
    }
    return;
  }

  if (opened.profile_line_window_phase == Phase::waiting_for_slider_pointer) {
    if (!opened.profile_line_window_slider_pointer_down ||
        !opened.profile_line_window_slider_pointer_up)
      return;
    uint8_t visible = 0;
    double changed_value = 0.0;
    if (!line_seek_slider_state(large_document_line_seek_slider_, &visible,
                                &changed_value, nullptr) ||
        visible == 0) {
      fail("compositor_slider_state_unavailable");
      return;
    }
    prototype::LineWindowSeekInfo info;
    if (!session.line_window_seek_info(&info) || info.byte_length <= 1) {
      fail("compositor_slider_seek_info_unavailable");
      return;
    }
    const long double scaled =
        static_cast<long double>(changed_value) *
        static_cast<long double>(info.byte_length - 1);
    const auto changed_offset = static_cast<std::uint64_t>(
        std::floor(scaled + 0.5L));
    if (changed_offset <= opened.profile_line_window_seek_previous_window_end ||
        changed_offset >= info.byte_length) {
      fail("compositor_slider_did_not_target_remote_window");
      return;
    }
    opened.profile_line_window_seek_requested_offset = changed_offset;
    opened.profile_line_window_phase = Phase::waiting_for_slider_seek;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-slider-profile input=compositor "
                 "action=pointer-seek-compositor requested_value=%.9f "
                 "requested_offset=%llu line=%llu pending=%u completed=%u "
                 "redraw_deferred=%u\n",
                 changed_value,
                 static_cast<unsigned long long>(changed_offset),
                 static_cast<unsigned long long>(info.line_number),
                 session.viewport_pending() ? 1U : 0U,
                 session.viewport_pending() ? 0U : 1U,
                 session.viewport_pending() &&
                         opened.large_document_line_seek_in_flight
                     ? 1U
                     : 0U);
  }

  if (opened.profile_line_window_phase == Phase::waiting_for_index_completion ||
      opened.profile_line_window_phase == Phase::ready_for_line_seek) {
    const bool seek_baseline_presented =
        opened.profile_line_window_phase == Phase::ready_for_line_seek;
    const auto progress = session.progress();
    if (progress.failed) {
      fail("index_failed");
      return;
    }
    if (!progress.index_complete || session.viewport_pending() ||
        session.operation_pending())
      return;

    if (opened.profile_line_window_require_presentations &&
        !seek_baseline_presented) {
      plainroot_toolkit_window_state_v1 state{};
      state.struct_size = sizeof(state);
      if (window_ == nullptr ||
          plainroot_toolkit_window_get_state(window_, &state) !=
              PLAINROOT_TOOLKIT_RESULT_OK ||
          (state.flags &
           PLAINROOT_TOOLKIT_WINDOW_PRESENTATION_FEEDBACK_AVAILABLE) == 0) {
        fail("seek_baseline_presentation_unavailable");
        return;
      }
      opened.profile_line_window_presentation_baseline =
          plainroot_toolkit_window_last_frame_sequence_v1(window_);
      opened.profile_line_window_phase = Phase::waiting_for_seek_baseline;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-seek-baseline-wait frame_sequence=%llu\n",
                   static_cast<unsigned long long>(
                       opened.profile_line_window_presentation_baseline));
      return;
    }

    prototype::LineWindowSeekInfo info;
    prototype::DocumentSelection selection;
    uint8_t visible = 0;
    double current_value = 0.0;
    const bool active_window =
        session.line_window_active_at(opened.profile_line_window_row_start);
    const bool seek_info_ready = session.line_window_seek_info(&info);
    const bool selection_ready = session.document_selection(&selection);
    const char *slider_state_failure = nullptr;
    const bool slider_state_ready = line_seek_slider_state(
        large_document_line_seek_slider_, &visible, &current_value,
        &slider_state_failure);
    const bool cursor_offset_valid =
        selection_ready && selection.cursor >= info.cursor_offset;
    const bool line_window_valid = info.byte_length > 1 &&
                                   info.window_length != 0;
    if (!active_window || !seek_info_ready || !selection_ready ||
        !cursor_offset_valid || !slider_state_ready || visible == 0 ||
        !line_window_valid) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-slider-profile input=%s state="
                   "active_window=%u seek_info=%u selection=%u "
                   "cursor_offset_valid=%u slider_state=%s visible=%u "
                   "byte_length=%llu window_offset=%llu window_length=%llu "
                   "cursor=%llu cursor_offset=%llu slider_value=%.9f\n",
                   input_name, active_window ? 1U : 0U,
                   seek_info_ready ? 1U : 0U,
                   selection_ready ? 1U : 0U,
                   cursor_offset_valid ? 1U : 0U,
                   slider_state_failure != nullptr ? slider_state_failure
                                                   : "ok",
                   visible,
                   static_cast<unsigned long long>(info.byte_length),
                   static_cast<unsigned long long>(info.window_offset),
                   static_cast<unsigned long long>(info.window_length),
                   static_cast<unsigned long long>(selection.cursor),
                   static_cast<unsigned long long>(info.cursor_offset),
                   current_value);
      fail("slider_not_visible_or_long_line_unavailable");
      return;
    }

    if (info.window_length >
        std::numeric_limits<std::uint64_t>::max() - info.window_offset) {
      fail("window_end_overflow");
      return;
    }
    const std::uint64_t window_end =
        info.window_offset + info.window_length;
    // A pointer seek should exercise a genuinely distant byte offset in the
    // large-file profile. Keyboard mode still checks the slider's small-step
    // behavior through its normal one-percent key increment.
    const double requested_value = std::clamp(
        current_value + (pointer_input ? 0.75 : 0.01), 0.0, 1.0);
    const long double scaled =
        static_cast<long double>(requested_value) *
        static_cast<long double>(info.byte_length - 1);
    const std::uint64_t requested_offset = static_cast<std::uint64_t>(
        std::floor(scaled + 0.5L));
    if (requested_offset <= window_end || requested_offset >= info.byte_length) {
      fail("slider_step_did_not_target_remote_window");
      return;
    }

    opened.profile_line_window_seek_line = info.line_number;
    opened.profile_line_window_seek_document_base =
        selection.cursor - info.cursor_offset;
    opened.profile_line_window_seek_previous_window_end = window_end;
    if (compositor_pointer_input) {
      if (window_ == nullptr || context_ == nullptr) {
        fail("slider_pointer_layout_unavailable");
        return;
      }
      plainroot_ui_rect_v1 content_bounds{};
      content_bounds.struct_size = sizeof(content_bounds);
      if (plainroot_toolkit_window_get_content_bounds_v1(
              window_, &content_bounds) != PLAINROOT_TOOLKIT_RESULT_OK ||
          content_bounds.width <= 0.0F || content_bounds.height <= 0.0F ||
          plainroot_ui_context_layout_v1(context_, &content_bounds) !=
              PLAINROOT_UI_RESULT_OK) {
        fail("slider_pointer_layout_unavailable");
        return;
      }
      plainroot_ui_rect_v1 bounds{};
      bounds.struct_size = sizeof(bounds);
      if (plainroot_ui_widget_bounds_v1(large_document_line_seek_slider_,
                                        &bounds) != PLAINROOT_UI_RESULT_OK ||
          !std::isfinite(bounds.x) || !std::isfinite(bounds.y) ||
          !std::isfinite(bounds.width) || !std::isfinite(bounds.height) ||
          bounds.width <= 14.0F || bounds.height <= 0.0F) {
        fail("slider_pointer_bounds_unavailable");
        return;
      }
      opened.profile_line_window_slider_pointer_down = false;
      opened.profile_line_window_slider_pointer_up = false;
      opened.profile_line_window_phase = Phase::waiting_for_slider_pointer;
      const float pointer_x =
          bounds.x + 7.0F + static_cast<float>(requested_value) *
                                  (bounds.width - 14.0F);
      const float pointer_y = bounds.y + bounds.height * 0.5F;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-slider-profile "
                   "compositor-slider-pointer-ready local_x=%.2f "
                   "local_y=%.2f bounds_x=%.2f bounds_y=%.2f "
                   "bounds_width=%.2f bounds_height=%.2f "
                   "requested_value=%.9f requested_offset=%llu\n",
                   pointer_x, pointer_y, bounds.x, bounds.y, bounds.width,
                   bounds.height, requested_value,
                   static_cast<unsigned long long>(requested_offset));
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
    uint8_t handled = 0;
    plainroot_ui_result_v1 event_result = PLAINROOT_UI_RESULT_OK;
    if (pointer_input) {
      if (window_ == nullptr || context_ == nullptr) {
        fail("slider_pointer_layout_unavailable");
        return;
      }
      plainroot_ui_rect_v1 content_bounds{};
      content_bounds.struct_size = sizeof(content_bounds);
      const auto content_bounds_result =
          plainroot_toolkit_window_get_content_bounds_v1(window_,
                                                         &content_bounds);
      if (content_bounds_result != PLAINROOT_TOOLKIT_RESULT_OK ||
          content_bounds.width <= 0.0F || content_bounds.height <= 0.0F ||
          plainroot_ui_context_layout_v1(context_, &content_bounds) !=
              PLAINROOT_UI_RESULT_OK) {
        fail("slider_pointer_layout_unavailable");
        return;
      }
      plainroot_ui_rect_v1 bounds{};
      bounds.struct_size = sizeof(bounds);
      if (plainroot_ui_widget_bounds_v1(large_document_line_seek_slider_,
                                        &bounds) != PLAINROOT_UI_RESULT_OK ||
          !std::isfinite(bounds.x) || !std::isfinite(bounds.y) ||
          !std::isfinite(bounds.width) || !std::isfinite(bounds.height) ||
          bounds.width <= 14.0F || bounds.height <= 0.0F) {
        fail("slider_pointer_bounds_unavailable");
        return;
      }
      event.type = PLAINROOT_UI_EVENT_POINTER_DOWN;
      event.x = bounds.x + 7.0F + static_cast<float>(requested_value) *
                                       (bounds.width - 14.0F);
      event.y = bounds.y + bounds.height * 0.5F;
      event_result =
          plainroot_ui_context_handle_event_v2(context_, &event, &handled);
      if (event_result == PLAINROOT_UI_RESULT_OK) {
        event.type = PLAINROOT_UI_EVENT_POINTER_UP;
        event_result = plainroot_ui_context_handle_event_v2(
            context_, &event, &handled);
      }
    } else {
      const auto focus_result =
          plainroot_ui_widget_accessibility_perform_action_v1(
              large_document_line_seek_slider_,
              PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
      if (focus_result != PLAINROOT_UI_RESULT_OK) {
        fail("slider_focus_failed");
        return;
      }
      event.type = PLAINROOT_UI_EVENT_KEY_DOWN;
      event.key = PLAINROOT_UI_KEY_RIGHT;
      event_result = plainroot_ui_context_handle_event_v2(
          context_, &event, &handled);
    }
    double changed_value = 0.0;
    const auto changed_value_result = plainroot_ui_slider_get_value_v1(
        large_document_line_seek_slider_, &changed_value);
    const bool changed_value_ready =
        changed_value_result == PLAINROOT_UI_RESULT_OK &&
        std::isfinite(changed_value);
    const long double changed_scaled =
        static_cast<long double>(changed_value_ready ? changed_value : 0.0) *
        static_cast<long double>(info.byte_length - 1);
    const std::uint64_t changed_offset =
        static_cast<std::uint64_t>(std::floor(changed_scaled + 0.5L));
    opened.profile_line_window_seek_requested_offset = changed_offset;
    prototype::LineWindowSeekInfo post_event_info;
    prototype::DocumentSelection post_event_selection;
    const bool post_event_state_ready =
        session.line_window_seek_info(&post_event_info) &&
        session.document_selection(&post_event_selection);
    const bool seek_pending = session.viewport_pending() &&
                              opened.large_document_line_seek_in_flight;
    const bool redraw_deferred =
        handled == PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
    const bool seek_completed =
        post_event_state_ready &&
        session.line_window_active_at(opened.profile_line_window_row_start) &&
        post_event_info.line_number == info.line_number &&
        post_event_info.window_offset > window_end &&
        post_event_selection.cursor >=
            opened.profile_line_window_seek_document_base &&
        post_event_selection.cursor -
                opened.profile_line_window_seek_document_base ==
            post_event_info.cursor_offset;
    if (event_result != PLAINROOT_UI_RESULT_OK ||
        (!pointer_input && handled == 0) ||
        !changed_value_ready ||
        changed_value <= current_value || changed_offset <= window_end ||
        (seek_pending && !redraw_deferred) ||
        (!seek_pending && !seek_completed)) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-slider-profile input=%s "
                   "event_result=%u handled=%u "
                   "value_result=%u old_value=%.9f changed_value=%.9f "
                   "changed_offset=%llu pending=%u in_flight=%u completed=%u "
                   "post_window_offset=%llu post_cursor_offset=%llu\n",
                   input_name, static_cast<unsigned>(event_result), handled,
                   static_cast<unsigned>(changed_value_result), current_value,
                   changed_value,
                   static_cast<unsigned long long>(changed_offset),
                   session.viewport_pending() ? 1U : 0U,
                   opened.large_document_line_seek_in_flight ? 1U : 0U,
                   seek_completed ? 1U : 0U,
                   static_cast<unsigned long long>(post_event_info.window_offset),
                   static_cast<unsigned long long>(post_event_info.cursor_offset));
      fail("slider_input_did_not_request_or_complete_remote_seek");
      return;
    }
    opened.profile_line_window_phase = Phase::waiting_for_slider_seek;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-slider-profile input=%s action=%s "
                 "old_value=%.9f requested_value=%.9f "
                 "requested_offset=%llu line=%llu pending=%u completed=%u "
                 "redraw_deferred=%u\n",
                 input_name, pointer_input ? "pointer-seek" : "right-key",
                 current_value, changed_value,
                 static_cast<unsigned long long>(changed_offset),
                 static_cast<unsigned long long>(info.line_number),
                 seek_pending ? 1U : 0U, seek_completed ? 1U : 0U,
                 redraw_deferred ? 1U : 0U);
    return;
  }

  if (opened.profile_line_window_phase != Phase::waiting_for_slider_seek)
    return;
  if (session.viewport_pending() || session.operation_pending() ||
      opened.large_document_line_seek_in_flight)
    return;

  prototype::LineWindowSeekInfo info;
  prototype::DocumentSelection selection;
  uint8_t visible = 0;
  double slider_value = 0.0;
  const char *slider_state_failure = nullptr;
  if (!session.line_window_seek_info(&info) ||
      !session.document_selection(&selection) ||
      !line_seek_slider_state(large_document_line_seek_slider_, &visible,
                              &slider_value, &slider_state_failure) ||
      visible == 0 || info.line_number != opened.profile_line_window_seek_line ||
      selection.anchor != selection.cursor ||
      selection.cursor < opened.profile_line_window_seek_document_base) {
    fail("slider_seek_completion_state_invalid");
    return;
  }

  const std::uint64_t actual_offset =
      selection.cursor - opened.profile_line_window_seek_document_base;
  const double expected_value = static_cast<double>(
      static_cast<long double>(info.cursor_offset) /
      static_cast<long double>(info.byte_length - 1));
  std::uint64_t expected_caret_offset =
      opened.profile_line_window_seek_requested_offset;
  const bool target_matches_caret =
      opened.profile_line_window_require_source_bidi ||
      (nearest_line_caret_offset(
           session, info, opened.profile_line_window_seek_requested_offset,
           &expected_caret_offset) &&
       actual_offset == expected_caret_offset);
  if (!session.line_window_active_at(opened.profile_line_window_row_start) ||
      actual_offset <= opened.profile_line_window_seek_previous_window_end ||
      actual_offset != info.cursor_offset || !target_matches_caret ||
      std::abs(slider_value - expected_value) > 1e-12) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-slider-profile input=%s "
                 "requested_offset=%llu expected_caret_offset=%llu "
                 "actual_offset=%llu window_offset=%llu "
                 "target_matches_caret=%u slider_value=%.12f "
                 "expected_value=%.12f\n",
                 input_name,
                 static_cast<unsigned long long>(
                     opened.profile_line_window_seek_requested_offset),
                 static_cast<unsigned long long>(expected_caret_offset),
                 static_cast<unsigned long long>(actual_offset),
                 static_cast<unsigned long long>(info.window_offset),
                 target_matches_caret ? 1U : 0U, slider_value, expected_value);
    fail("slider_seek_caret_or_value_mismatch");
    return;
  }

  if (begin_large_document_line_window_presentation(opened, "slider-seek"))
    return;
  if (opened.profile_line_window_action_started_at.has_value()) {
    const double elapsed_ms = std::chrono::duration<double, std::milli>(
        prototype::LargeDocumentProfileClock::now() -
        *opened.profile_line_window_action_started_at).count();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile step=slider-seek success=1 "
                 "input=%s "
                 "elapsed_ms=%.3f text_bytes=%zu requested_offset=%llu "
                 "actual_offset=%llu slider_value=%.9f\n",
                 input_name, elapsed_ms, session.viewport_text().size(),
                 static_cast<unsigned long long>(
                     opened.profile_line_window_seek_requested_offset),
                 static_cast<unsigned long long>(actual_offset), slider_value);
    if (opened.profile_line_window_wait_for_post_edit_source_bidi)
      opened.profile_line_window_post_edit_source_bidi_started_at =
          opened.profile_line_window_action_started_at;
    opened.profile_line_window_action_started_at.reset();
  }
  if (opened.profile_line_window_wait_for_post_edit_source_bidi) {
    const auto *view_line = line_seek_model_line(session);
    const bool source_bidi_ready =
        view_line != nullptr && view_line->source_bidi_window_resolved &&
        !view_line->source_bidi_visual_runs.empty() &&
        opened.profile_line_window_source_bidi_summary_installed;
    if (view_line == nullptr ||
        (!source_bidi_ready && !session.source_bidi_refinement_pending())) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile "
                   "step=post-edit-source-bidi-ready success=0 "
                   "reason=refinement_not_pending line_found=%u "
                   "resolved=%u visual_runs=%zu summary_installed=%u\n",
                   view_line != nullptr ? 1U : 0U,
                   view_line != nullptr && view_line->source_bidi_window_resolved
                       ? 1U
                       : 0U,
                   view_line != nullptr
                       ? view_line->source_bidi_visual_runs.size()
                       : 0U,
                   opened.profile_line_window_source_bidi_summary_installed
                       ? 1U
                       : 0U);
      fail("post_edit_source_bidi_refinement_not_pending");
      return;
    }
    if (source_bidi_ready) {
      opened.profile_line_window_phase =
          Phase::waiting_for_post_edit_source_bidi;
      update_large_document_line_seek_profile(opened, session);
      return;
    }
    opened.profile_line_window_phase = Phase::waiting_for_post_edit_source_bidi;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile "
                 "step=post-edit-source-bidi-wait started=1 line=%llu "
                 "window_offset=%llu revision=%llu\n",
                 static_cast<unsigned long long>(view_line->line_number),
                 static_cast<unsigned long long>(view_line->window_offset),
                 static_cast<unsigned long long>(session.revision()));
    return;
  }
  if (pointer_input) {
    opened.profile_line_window_phase = Phase::waiting_for_pointer_caret;
    opened.profile_line_window_pointer_caret_dispatched = false;
    update_large_document_pointer_caret_profile(opened, session);
    return;
  }
  complete_large_document_line_seek_profile(opened, session, input_name);
}

void EditorUi::complete_large_document_line_seek_profile(
    OpenDocument &opened, prototype::LargeDocumentSession &session,
    const char *input_name) {
  opened.profile_line_window_phase = LargeLineWindowProfilePhase::complete;
  opened.profile_line_window_started_at.reset();
  const auto progress = session.progress();
  std::fprintf(stderr,
               "plainroot-editor-large-profile "
               "op=line-window-key-profile success=1 "
               "edit=1 undo=1 redo=1 save=1 conflict=1 overwrite=1 "
               "enter_guard=1 shift_enter_guard=1 save_responsiveness=1 "
               "index_complete_after_edit=1 line_seek=1 "
               "line_seek_input=%s insert_at=%llu "
               "bytes_scanned=%llu source_bytes=%llu lines=%llu\n",
               input_name,
               static_cast<unsigned long long>(
                   opened.profile_line_window_expected_insert_offset),
               static_cast<unsigned long long>(progress.bytes_scanned),
               static_cast<unsigned long long>(progress.source_size_bytes),
               static_cast<unsigned long long>(progress.known_line_starts));
  plainroot_toolkit_application_quit(application_);
}

}  // namespace plainroot::editor
