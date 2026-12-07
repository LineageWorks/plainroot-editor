#include "editor_ui.hpp"
#include "large_document_profile.hpp"
#include "large_document_grapheme.hpp"

#include <plainroot/ui/widgets.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <string_view>

namespace plainroot::editor {
namespace {

using ProfileClock = prototype::LargeDocumentProfileClock;
constexpr std::string_view kElision = "\xe2\x80\xa6";
constexpr std::string_view kSaveAsConflictContents =
    "external save target\n";
constexpr std::size_t kProfileWindowBoundarySlackBytes = 64;

bool valid_profile_window_size(std::string_view line) {
  constexpr std::size_t maximum_bytes =
      prototype::LargeDocumentSession::kMaximumEditableLineBytes;
  return line.size() <= maximum_bytes &&
         line.size() >= maximum_bytes - kProfileWindowBoundarySlackBytes;
}

bool is_utf8_boundary(std::string_view text, std::size_t offset) {
  return offset <= text.size() &&
         (offset == text.size() ||
          (static_cast<unsigned char>(text[offset]) & 0xc0U) != 0x80U);
}

std::size_t profile_grapheme_midpoint(std::string_view text) {
  std::size_t boundary = 0;
  if (!prototype::detail::nearest_grapheme_boundary(
          text, text.size() / 2, &boundary))
    return 0;
  return boundary;
}

bool file_contents_match(const std::string &path,
                         std::string_view expected) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return false;
  const std::string contents{std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>()};
  return contents == expected;
}

std::string_view viewport_line(const prototype::LargeDocumentSession &session,
                               std::size_t line_start) {
  const std::string &viewport = session.viewport_text();
  if (line_start >= viewport.size())
    return {};
  const std::size_t line_end = viewport.find('\n', line_start);
  const std::size_t end =
      line_end == std::string::npos ? viewport.size() : line_end;
  return std::string_view(viewport).substr(line_start, end - line_start);
}

const prototype::ViewLine *viewport_model_line(
    const prototype::LargeDocumentSession &session, std::size_t line_start) {
  std::size_t current_start = 0;
  for (const auto &line : session.viewport_lines()) {
    if (current_start == line_start)
      return &line;
    const std::size_t newline = session.viewport_text().find('\n', current_start);
    if (newline == std::string::npos)
      break;
    current_start = newline + 1;
  }
  return nullptr;
}

bool source_bidi_window_edge_is_rtl(const prototype::ViewLine &line,
                                    bool logical_start,
                                    bool fallback_rtl) {
  if (!line.source_bidi_window_resolved)
    return fallback_rtl;

  std::uint64_t boundary = line.window_offset;
  if (!logical_start) {
    if (line.utf8.size() >
        std::numeric_limits<std::uint64_t>::max() - boundary)
      return fallback_rtl;
    boundary += line.utf8.size();
  }

  std::uint32_t edge_level = 0;
  bool edge_found = false;
  for (const auto &run : line.source_bidi_visual_runs) {
    if ((logical_start && run.byte_start == boundary) ||
        (!logical_start && run.byte_end == boundary)) {
      edge_level = run.resolved_level;
      edge_found = true;
      break;
    }
  }
  const bool has_neighbor = logical_start ? line.source_bidi_has_preceding_level
                                          : line.source_bidi_has_following_level;
  const std::uint32_t neighbor_level =
      logical_start ? line.source_bidi_preceding_resolved_level
                    : line.source_bidi_following_resolved_level;
  if (!edge_found || !has_neighbor ||
      ((edge_level ^ neighbor_level) & 1U) != 0)
    return fallback_rtl;
  return (edge_level & 1U) != 0;
}

bool viewport_matches_profile_snapshot(
    const prototype::LargeDocumentSession &session,
    std::string_view expected) {
  const std::string &actual = session.viewport_text();
  if (actual == expected)
    return true;
  return session.progress().index_complete &&
         actual.size() > expected.size() &&
         actual.compare(0, expected.size(), expected) == 0 &&
         actual[expected.size()] == '\n';
}

bool viewport_matches_right_clipped_profile_line(
    const prototype::LargeDocumentSession &session, std::string_view expected,
    std::size_t line_start, std::size_t maximum_clipped_bytes,
    std::size_t *clipped_bytes, bool *suffix_compared) {
  if (clipped_bytes != nullptr)
    *clipped_bytes = 0;
  if (suffix_compared != nullptr)
    *suffix_compared = false;
  const std::string &actual = session.viewport_text();
  if (actual.size() >= expected.size() || line_start > expected.size() ||
      line_start > actual.size())
    return false;

  const std::size_t expected_line_end = expected.find('\n', line_start);
  const std::size_t actual_line_end = actual.find('\n', line_start);

  if (expected_line_end == std::string_view::npos &&
      actual_line_end == std::string::npos) {
    const std::size_t clipped = expected.size() - actual.size();
    const std::string_view actual_line(actual.data() + line_start,
                                       actual.size() - line_start);
    const std::string_view expected_line = expected.substr(line_start);
    if (clipped > maximum_clipped_bytes ||
        actual.size() + clipped != expected.size() ||
        actual.compare(0, line_start, expected.data(), line_start) != 0 ||
        expected_line.size() <= actual_line.size() ||
        expected_line.compare(0, actual_line.size(), actual_line) != 0 ||
        !is_utf8_boundary(expected_line, actual_line.size()))
      return false;

    if (clipped_bytes != nullptr)
      *clipped_bytes = clipped;
    return true;
  }

  if (expected_line_end == std::string_view::npos ||
      actual_line_end == std::string::npos ||
      expected_line_end - line_start <= actual_line_end - line_start)
    return false;

  const std::size_t clipped = expected_line_end - actual_line_end;
  const std::string_view actual_line(actual.data() + line_start,
                                     actual_line_end - line_start);
  const std::string_view expected_line = expected.substr(
      line_start, expected_line_end - line_start);
  if (clipped > maximum_clipped_bytes ||
      actual.size() + clipped != expected.size() ||
      actual.compare(0, line_start, expected.data(), line_start) != 0 ||
      expected_line.compare(0, actual_line.size(), actual_line) != 0 ||
      !is_utf8_boundary(expected_line, actual_line.size()) ||
      actual.compare(actual_line_end, std::string::npos, expected.data() +
                         expected_line_end,
                     expected.size() - expected_line_end) != 0)
    return false;

  if (clipped_bytes != nullptr)
    *clipped_bytes = clipped;
  if (suffix_compared != nullptr)
    *suffix_compared = true;
  return true;
}

bool find_placeholder_line(const std::string &viewport,
                           std::size_t *line_start) {
  if (line_start == nullptr)
    return false;
  std::size_t start = 0;
  while (start < viewport.size()) {
    const std::size_t end = viewport.find('\n', start);
    const std::size_t length =
        (end == std::string::npos ? viewport.size() : end) - start;
    if (std::string_view(viewport).substr(start, length) == kElision) {
      *line_start = start;
      return true;
    }
    if (end == std::string::npos)
      break;
    start = end + 1;
  }
  return false;
}

} // namespace

void EditorUi::update_large_document_line_window_profile(
    OpenDocument &opened, prototype::LargeDocumentSession &session) {
  using Phase = LargeLineWindowProfilePhase;
  if (!opened.profile_line_window_enabled || &opened != active_open_document_ ||
      opened.profile_line_window_phase == Phase::complete ||
      opened.profile_line_window_phase == Phase::failed)
    return;

  const auto now = ProfileClock::now();
  if (opened.profile_line_window_started_at.has_value() &&
      now - *opened.profile_line_window_started_at >
          (opened.profile_line_window_require_source_bidi
               ? std::chrono::seconds(300)
               : std::chrono::seconds(120))) {
    const Phase phase = opened.profile_line_window_phase;
    const auto progress = session.progress();
    opened.profile_line_window_phase = Phase::failed;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile success=0 reason=timeout "
                 "phase=%u index_complete=%u viewport_ready=%u "
                 "viewport_pending=%u\n",
                 static_cast<unsigned>(phase),
                 progress.index_complete ? 1U : 0U,
                 session.viewport_ready() ? 1U : 0U,
                 session.viewport_pending() ? 1U : 0U);
    plainroot_toolkit_application_quit(application_);
    return;
  }
  if (opened.profile_line_window_action_started_at.has_value() &&
      now - *opened.profile_line_window_action_started_at >
          (opened.profile_line_window_require_source_bidi
               ? std::chrono::seconds(240)
               : std::chrono::seconds(30))) {
    opened.profile_line_window_phase = Phase::failed;
    std::fprintf(
        stderr, "plainroot-editor-large-profile "
                "op=line-window-key-profile success=0 reason=window_timeout\n");
    plainroot_toolkit_application_quit(application_);
    return;
  }

  const auto fail = [this, &opened](const char *reason) {
    if (large_document_save_profile_ != nullptr)
      large_document_save_profile_->stop();
    opened.profile_line_window_phase = Phase::failed;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile success=0 reason=%s\n",
                 reason);
    plainroot_toolkit_application_quit(application_);
  };
  const auto send_key = [this, &session](std::uint32_t key,
                                         std::uint32_t modifiers) {
    const auto dispatch_started = ProfileClock::now();
    if (text_area_ == nullptr || context_ == nullptr || window_ == nullptr) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile input=unavailable\n");
      return false;
    }
    plainroot_ui_rect_v1 bounds{};
    bounds.struct_size = sizeof(bounds);
    const auto bounds_result =
        plainroot_toolkit_window_get_content_bounds_v1(window_, &bounds);
    if (bounds_result != PLAINROOT_TOOLKIT_RESULT_OK || bounds.width <= 0 ||
        bounds.height <= 0) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile input=bounds-unavailable "
                   "result=%u width=%.1f height=%.1f\n",
                   static_cast<unsigned>(bounds_result), bounds.width,
                   bounds.height);
      return false;
    }
    const auto layout_started = ProfileClock::now();
    const auto layout_result =
        plainroot_ui_context_layout_v1(context_, &bounds);
    const auto layout_finished = ProfileClock::now();
    if (layout_result != PLAINROOT_UI_RESULT_OK) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile input=layout-failed "
                   "result=%u width=%.1f height=%.1f\n",
                   static_cast<unsigned>(layout_result), bounds.width,
                   bounds.height);
      return false;
    }
    const auto focus_started = ProfileClock::now();
    const auto focus_result = plainroot_ui_widget_accessibility_perform_action_v1(
        text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
    const auto focus_finished = ProfileClock::now();
    if (focus_result != PLAINROOT_UI_RESULT_OK) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile input=focus-failed "
                   "result=%u\n",
                   static_cast<unsigned>(focus_result));
      return false;
    }
    plainroot_ui_event_v1 event{};
    event.struct_size = sizeof(event);
    event.type = PLAINROOT_UI_EVENT_KEY_DOWN;
    event.key = key;
    event.modifiers = modifiers;
    std::uint8_t handled = 0;
    const auto progress_before = session.progress();
    const auto event_started_ns =
        prototype::large_document_profile_monotonic_ns();
    const auto event_started = ProfileClock::now();
    const auto event_result =
        plainroot_ui_context_handle_event_v2(context_, &event, &handled);
    const auto event_finished = ProfileClock::now();
    const auto event_finished_ns =
        prototype::large_document_profile_monotonic_ns();
    const auto progress_after = session.progress();
    const auto milliseconds = [](auto later, auto earlier) {
      return std::chrono::duration<double, std::milli>(later - earlier)
          .count();
    };
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile input=dispatch key=%u "
                 "modifiers=%u result=%u handled=%u layout_ms=%.3f "
                 "focus_ms=%.3f event_ms=%.3f dispatch_ms=%.3f "
                 "event_started_ns=%llu event_finished_ns=%llu "
                 "index_complete_before=%u bytes_scanned_before=%llu "
                 "index_complete_after=%u bytes_scanned_after=%llu\n",
                 key, modifiers, static_cast<unsigned>(event_result),
                 static_cast<unsigned>(handled),
                 milliseconds(layout_finished, layout_started),
                 milliseconds(focus_finished, focus_started),
                 milliseconds(event_finished, event_started),
                 milliseconds(event_finished, dispatch_started),
                 static_cast<unsigned long long>(event_started_ns),
                 static_cast<unsigned long long>(event_finished_ns),
                 progress_before.index_complete ? 1U : 0U,
                 static_cast<unsigned long long>(progress_before.bytes_scanned),
                 progress_after.index_complete ? 1U : 0U,
                 static_cast<unsigned long long>(progress_after.bytes_scanned));
    return event_result == PLAINROOT_UI_RESULT_OK && handled != 0;
  };
  const auto window_bounds_ready = [this]() {
    if (window_ == nullptr) return false;
    plainroot_ui_rect_v1 bounds{};
    bounds.struct_size = sizeof(bounds);
    const auto result =
        plainroot_toolkit_window_get_content_bounds_v1(window_, &bounds);
    return result == PLAINROOT_TOOLKIT_RESULT_OK && bounds.width > 0 &&
           bounds.height > 0;
  };
  const auto set_selection_range = [this, &session](std::size_t anchor,
                                                    std::size_t cursor) {
    session.set_selection({anchor, cursor});
    const auto result =
        plainroot_ui_text_area_set_selection_v1(text_area_, anchor, cursor);
    if (result != PLAINROOT_UI_RESULT_OK) {
      std::size_t widget_anchor = 0;
      std::size_t widget_cursor = 0;
      const auto selection_result = plainroot_ui_text_area_get_selection_v1(
          text_area_, &widget_anchor, &widget_cursor);
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile selection-sync-failed "
                   "result=%u requested_anchor=%zu requested_cursor=%zu "
                   "viewport_bytes=%zu "
                   "widget_selection_result=%u widget_anchor=%zu "
                   "widget_cursor=%zu\n",
                   static_cast<unsigned>(result), anchor, cursor,
                   session.viewport_text().size(),
                   static_cast<unsigned>(selection_result), widget_anchor,
                   widget_cursor);
    }
    return result == PLAINROOT_UI_RESULT_OK;
  };
  const auto set_selection = [&set_selection_range](std::size_t cursor) {
    return set_selection_range(cursor, cursor);
  };
  const auto begin_action = [this, &opened]() {
    opened.profile_line_window_action_started_at = ProfileClock::now();
    opened.profile_line_window_action_started_monotonic_ns =
        opened.profile_line_window_require_presentations
            ? prototype::large_document_profile_monotonic_ns()
            : 0;
    opened.profile_line_window_presentation_baseline =
        opened.profile_line_window_require_presentations && window_ != nullptr
            ? plainroot_toolkit_window_last_frame_sequence_v1(window_)
            : 0;
    if (opened.profile_line_window_require_presentations)
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-action-started action_started_ns=%llu "
                   "baseline_frame_sequence=%llu\n",
                   static_cast<unsigned long long>(
                       opened.profile_line_window_action_started_monotonic_ns),
                   static_cast<unsigned long long>(
                       opened.profile_line_window_presentation_baseline));
  };
  const auto log_step = [&opened, &session](const char *step,
                                            std::size_t text_bytes) {
    if (!opened.profile_line_window_action_started_at.has_value())
      return;
    const auto elapsed = std::chrono::duration<double, std::milli>(
        ProfileClock::now() - *opened.profile_line_window_action_started_at);
    const auto progress = session.progress();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile step=%s success=1 "
                 "elapsed_ms=%.3f text_bytes=%zu "
                 "index_complete_at_first_request=%u "
                 "index_complete_at_completion=%u bytes_scanned=%llu\n",
                 step, elapsed.count(), text_bytes,
                 opened.profile_line_window_index_complete_at_first_request
                     ? 1U
                     : 0U,
                 progress.index_complete ? 1U : 0U,
                 static_cast<unsigned long long>(progress.bytes_scanned));
    opened.profile_line_window_action_started_at.reset();
  };

  if (session.progress().failed) {
    fail("document_index_failed");
    return;
  }

  switch (opened.profile_line_window_phase) {
  case Phase::waiting_for_placeholder: {
    const auto progress = session.progress();
    if (opened.profile_line_window_require_source_bidi &&
        !opened.profile_line_window_source_bidi_during_index &&
        !progress.index_complete)
      return;
    if (!session.viewport_ready() || session.viewport_pending() ||
        !session.can_accept_view_edits() || !window_bounds_ready())
      return;
    const std::string &viewport = session.viewport_text();
    std::size_t line_start = 0;
    if (!find_placeholder_line(viewport, &line_start)) {
      if (!progress.index_complete)
        return;
      const std::uint64_t current_first_line = session.first_line();
      if (current_first_line != 1 &&
          session.navigate_to_line(1) ==
              prototype::RequestStatus::queued) {
        std::fprintf(stderr,
                     "plainroot-editor-large-profile "
                     "op=line-window-key-profile "
                     "action=restore-document-start current_line=%llu "
                     "target_line=1\n",
                     static_cast<unsigned long long>(current_first_line));
        return;
      }
      fail(current_first_line == 1
               ? "oversized_placeholder_not_found_at_document_start"
               : "oversized_placeholder_not_found_and_reposition_failed");
      return;
    }
    opened.profile_line_window_row_start = line_start;
    if (!set_selection(line_start)) {
      fail("placeholder_selection_failed");
      return;
    }
    opened.profile_line_window_index_complete_at_first_request =
        progress.index_complete;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile action=enter-request "
                 "index_complete=%u bytes_scanned=%llu\n",
                 progress.index_complete ? 1U : 0U,
                 static_cast<unsigned long long>(progress.bytes_scanned));
    begin_action();
    if (!send_key(PLAINROOT_UI_KEY_ENTER, 0)) {
      fail("enter_did_not_request_first_window");
      return;
    }
    opened.profile_line_window_phase = Phase::waiting_for_first_window;
    return;
  }

  case Phase::waiting_for_first_window: {
    if (session.viewport_pending())
      return;
    if (!session.line_window_active_at(opened.profile_line_window_row_start)) {
      fail("first_window_not_active");
      return;
    }
    const std::string_view line =
        viewport_line(session, opened.profile_line_window_row_start);
    if (line.empty() || line == kElision ||
        !valid_profile_window_size(line)) {
      fail("first_window_invalid");
      return;
    }
    const prototype::ViewLine *view_line =
        viewport_model_line(session, opened.profile_line_window_row_start);
    if (opened.profile_line_window_require_source_bidi) {
      if (view_line == nullptr) {
        fail("source_bidi_window_missing_from_viewport");
        return;
      }
      if (!view_line->source_bidi_window_resolved) {
        if (!opened.profile_line_window_visible_reported &&
            opened.profile_line_window_action_started_at.has_value()) {
          const auto elapsed = std::chrono::duration<double, std::milli>(
              now - *opened.profile_line_window_action_started_at);
          std::fprintf(stderr,
                       "plainroot-editor-large-profile "
                       "op=line-window-key-profile step=window-visible "
                       "success=1 elapsed_ms=%.3f text_bytes=%zu\n",
                       elapsed.count(), line.size());
          opened.profile_line_window_visible_reported = true;
        }
        if (!opened.profile_line_window_bidi_input_checked) {
          if (!session.source_bidi_refinement_pending()) {
            const auto progress = session.progress();
            if (opened.profile_line_window_source_bidi_during_index &&
                progress.indexed_line_starts <= view_line->line_number) {
              if (progress.index_complete) {
                fail("document_index_finished_before_line_boundary");
                return;
              }
              if (opened.profile_line_window_require_presentations &&
                  !opened.profile_line_window_provisional_presented &&
                  begin_large_document_line_window_presentation(
                      opened, "enter-provisional"))
                return;
              return;
            }
            fail("source_bidi_refinement_not_pending_for_input_profile");
            return;
          }
          const std::size_t input_cursor =
              opened.profile_line_window_row_start +
              profile_grapheme_midpoint(line);
          if (!set_selection(input_cursor)) {
            fail("bidi_input_selection_failed");
            return;
          }
          const auto input_started = ProfileClock::now();
          const bool input_handled = send_key(PLAINROOT_UI_KEY_RIGHT, 0);
          const double input_elapsed_ms =
              std::chrono::duration<double, std::milli>(
                  ProfileClock::now() - input_started)
                  .count();
          std::size_t input_anchor_after = 0;
          std::size_t input_cursor_after = 0;
          std::uint32_t input_anchor_affinity_after = 0;
          std::uint32_t input_cursor_affinity_after = 0;
          const bool selection_read =
              plainroot_ui_text_area_get_selection_v2(
                  text_area_, &input_anchor_after, &input_cursor_after,
                  &input_anchor_affinity_after,
                  &input_cursor_affinity_after) == PLAINROOT_UI_RESULT_OK;
          const auto input_progress = session.progress();
          if (!input_handled ||
              !selection_read || input_cursor_after == input_cursor ||
              session.viewport_pending() || session.operation_pending() ||
              !session.source_bidi_refinement_pending() ||
              (opened.profile_line_window_source_bidi_during_index &&
               input_progress.index_complete) ||
              input_elapsed_ms > 100.0) {
            std::fprintf(stderr,
                         "plainroot-editor-large-profile "
                         "op=line-window-key-profile "
                         "step=input-during-bidi success=0 "
                         "elapsed_ms=%.3f handled=%u pending=%u "
                         "index_complete=%u bytes_scanned=%llu\n",
                         input_elapsed_ms, input_handled ? 1U : 0U,
                         session.source_bidi_refinement_pending() ? 1U : 0U,
                         input_progress.index_complete ? 1U : 0U,
                         static_cast<unsigned long long>(
                             input_progress.bytes_scanned));
            fail("input_blocked_during_source_bidi_refinement");
            return;
          }
          std::fprintf(stderr,
                       "plainroot-editor-large-profile "
                       "op=line-window-key-profile "
                       "step=input-during-bidi success=1 "
                       "elapsed_ms=%.3f text_bytes=%zu "
                       "index_complete=%u bytes_scanned=%llu "
                       "source_bidi_pending=1\n",
                       input_elapsed_ms, line.size(),
                       input_progress.index_complete ? 1U : 0U,
                       static_cast<unsigned long long>(
                           input_progress.bytes_scanned));
          opened.profile_line_window_bidi_input_checked = true;
        }
        if (opened.profile_line_window_require_presentations &&
            !opened.profile_line_window_provisional_presented &&
            begin_large_document_line_window_presentation(
                opened, "enter-provisional"))
          return;
        return;
      }
      if (view_line->source_bidi_visual_runs.empty() ||
          !opened.profile_line_window_source_bidi_summary_installed) {
        const std::size_t run_count =
            view_line == nullptr ? 0
                                 : view_line->source_bidi_visual_runs.size();
        std::fprintf(
            stderr,
            "plainroot-editor-large-profile "
            "op=line-window-source-bidi success=0 "
            "line_found=%u resolved=%u visual_runs=%zu "
            "summary_installed=%u\n",
            view_line != nullptr ? 1U : 0U,
            view_line != nullptr && view_line->source_bidi_window_resolved ? 1U
                                                                           : 0U,
            run_count,
            opened.profile_line_window_source_bidi_summary_installed ? 1U : 0U);
        fail("source_bidi_window_not_installed_in_ui");
        return;
      }
      if (!view_line->source_bidi_global_navigation_resolved &&
          !view_line->source_bidi_global_navigation_terminal())
        return;
      if (view_line->source_bidi_global_navigation_terminal()) {
        std::fprintf(stderr,
                     "plainroot-editor-large-profile "
                     "op=line-window-source-bidi success=0 terminal=1 "
                     "status=%u visual_runs=%zu summary_installed=1\n",
                     view_line->source_bidi_global_navigation_status,
                     view_line->source_bidi_visual_runs.size());
        fail("source_bidi_global_navigation_unavailable");
        return;
      }
      const auto progress = session.progress();
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-source-bidi success=1 "
                   "index_complete=%u bytes_scanned=%llu "
                   "visual_runs=%zu summary_installed=1 "
                   "global_navigation=1 navigation_runs=%zu\n",
                   progress.index_complete ? 1U : 0U,
                   static_cast<unsigned long long>(progress.bytes_scanned),
                   view_line->source_bidi_visual_runs.size(),
                   view_line->source_bidi_navigation_runs.size());
    }
    if (opened.profile_line_window_require_presentations) {
      if (opened.profile_line_window_require_source_bidi) {
        if (!opened.profile_line_window_provisional_presented &&
            begin_large_document_line_window_presentation(
                opened, "enter-provisional"))
          return;
        if (!opened.profile_line_window_provisional_presented ||
            !opened.profile_line_window_source_bidi_presented)
          return;
      } else if (begin_large_document_line_window_presentation(
                     opened, "enter")) {
        return;
      }
    }
    log_step("enter", line.size());
    if (!set_selection(opened.profile_line_window_row_start + line.size())) {
      fail("window_end_selection_failed");
      return;
    }
    const std::size_t line_end =
        opened.profile_line_window_row_start + line.size();
    const bool paragraph_rtl = session.paragraph_is_rtl_at(
        line_end, text_direction_ == PLAINROOT_UI_TEXT_RTL);
    const bool boundary_rtl = view_line != nullptr
        ? source_bidi_window_edge_is_rtl(*view_line, false, paragraph_rtl)
        : paragraph_rtl;
    const std::uint32_t next_window_key =
        boundary_rtl ? PLAINROOT_UI_KEY_LEFT : PLAINROOT_UI_KEY_RIGHT;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile navigation=next-window "
                 "physical_key=%s boundary_rtl=%u\n",
                 boundary_rtl ? "left" : "right", boundary_rtl ? 1U : 0U);
    if (opened.profile_line_window_compositor_key_input) {
      if (plainroot_ui_widget_accessibility_perform_action_v1(
              text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS) !=
          PLAINROOT_UI_RESULT_OK) {
        fail("compositor_key_focus_failed");
        return;
      }
      opened.profile_line_window_compositor_key = next_window_key;
      opened.profile_line_window_phase = Phase::waiting_for_compositor_key;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-compositor-key-ready "
                   "action=next-window key=%s boundary_rtl=%u\n",
                   boundary_rtl ? "left" : "right", boundary_rtl ? 1U : 0U);
      return;
    }
    begin_action();
    if (!send_key(next_window_key, 0) || !session.viewport_pending()) {
      fail("forward_key_did_not_request_next_window");
      return;
    }
    opened.profile_line_window_phase = Phase::waiting_for_next_window;
    return;
  }

  case Phase::waiting_for_compositor_key:
    return;

  case Phase::waiting_for_next_window: {
    if (session.viewport_pending())
      return;
    if (!session.line_window_active_at(opened.profile_line_window_row_start)) {
      fail("next_window_not_active");
      return;
    }
    const prototype::ViewLine *view_line =
        viewport_model_line(session, opened.profile_line_window_row_start);
    if (opened.profile_line_window_require_source_bidi &&
        (view_line == nullptr || !view_line->source_bidi_window_resolved))
      return;
    const std::string_view line =
        viewport_line(session, opened.profile_line_window_row_start);
    if (line.empty() || line == kElision ||
        !valid_profile_window_size(line)) {
      fail("next_window_invalid");
      return;
    }
    log_step("next-window", line.size());
    if (begin_large_document_line_window_presentation(opened, "next-window"))
      return;
    if (opened.profile_line_window_require_source_bidi) {
      if (view_line == nullptr ||
          view_line->window_offset >
              std::numeric_limits<std::uint64_t>::max() -
                  view_line->document_byte_offset) {
        fail("next_window_source_offset_invalid");
        return;
      }
      opened.profile_line_window_next_window_document_offset =
          view_line->document_byte_offset + view_line->window_offset;
    }
    if (!set_selection(opened.profile_line_window_row_start)) {
      fail("window_start_selection_failed");
      return;
    }
    const bool paragraph_rtl = session.paragraph_is_rtl_at(
        opened.profile_line_window_row_start,
        text_direction_ == PLAINROOT_UI_TEXT_RTL);
    const bool boundary_rtl = view_line != nullptr
        ? source_bidi_window_edge_is_rtl(*view_line, true, paragraph_rtl)
        : paragraph_rtl;
    const std::uint32_t previous_window_key =
        boundary_rtl ? PLAINROOT_UI_KEY_RIGHT : PLAINROOT_UI_KEY_LEFT;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile navigation=previous-window "
                 "physical_key=%s boundary_rtl=%u\n",
                 boundary_rtl ? "right" : "left", boundary_rtl ? 1U : 0U);
    begin_action();
    if (!send_key(previous_window_key, 0) || !session.viewport_pending()) {
      fail("backward_key_did_not_request_previous_window");
      return;
    }
    opened.profile_line_window_phase = Phase::waiting_for_previous_window;
    return;
  }

  case Phase::waiting_for_previous_window: {
    if (session.viewport_pending())
      return;
    if (!session.line_window_active_at(opened.profile_line_window_row_start)) {
      fail("previous_window_not_active");
      return;
    }
    const std::string_view line =
        viewport_line(session, opened.profile_line_window_row_start);
    const Selection selection = session.selection();
    const prototype::ViewLine *view_line =
        viewport_model_line(session, opened.profile_line_window_row_start);
    bool previous_position_valid = false;
    std::size_t expected_cursor =
        opened.profile_line_window_row_start +
        (line.size() >= 4 ? line.size() - 4 : 0);
    if (opened.profile_line_window_require_source_bidi) {
      prototype::DocumentSelection document_selection{};
      const bool has_document_selection =
          session.document_selection(&document_selection);
      std::uint64_t visible_window_start = 0;
      const bool visible_window_start_valid =
          view_line != nullptr &&
          view_line->window_offset <=
              std::numeric_limits<std::uint64_t>::max() -
                  view_line->document_byte_offset;
      if (visible_window_start_valid)
        visible_window_start = view_line->document_byte_offset +
                               view_line->window_offset;
      expected_cursor = opened.profile_line_window_row_start;
      previous_position_valid =
          view_line != nullptr && has_document_selection &&
          opened.profile_line_window_next_window_document_offset != 0 &&
          visible_window_start_valid &&
          visible_window_start <
              opened.profile_line_window_next_window_document_offset &&
          document_selection.cursor == visible_window_start &&
          selection.cursor == opened.profile_line_window_row_start;
    } else {
      previous_position_valid =
          selection.cursor == expected_cursor;
    }
    if (line.empty() || line == kElision ||
        !valid_profile_window_size(line) || !previous_position_valid) {
      prototype::DocumentSelection document_selection{};
      const bool has_document_selection =
          session.document_selection(&document_selection);
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile previous-window-invalid "
                   "line_bytes=%zu row_start=%zu cursor=%zu expected_cursor=%zu "
                   "window_offset=%llu model_bytes=%zu "
                   "document_cursor_valid=%u document_cursor=%llu\n",
                   line.size(), opened.profile_line_window_row_start,
                   selection.cursor, expected_cursor,
                   static_cast<unsigned long long>(
                       view_line == nullptr ? 0 : view_line->window_offset),
                   view_line == nullptr ? 0 : view_line->utf8.size(),
                   has_document_selection ? 1U : 0U,
                   static_cast<unsigned long long>(
                       has_document_selection ? document_selection.cursor : 0));
      fail("previous_window_invalid");
      return;
    }
    log_step("previous-window", line.size());
    if (begin_large_document_line_window_presentation(opened,
                                                      "previous-window"))
      return;
    if (!set_selection(opened.profile_line_window_row_start +
                       profile_grapheme_midpoint(line))) {
      fail("in_window_selection_failed");
      return;
    }
    const std::string viewport_before = session.viewport_text();
    // This profile exercises an edit and undo before testing the line-window
    // guard, so the document may already be dirty. Verify Enter leaves the
    // existing state unchanged instead of requiring a clean document.
    const bool dirty_before_enter = session.dirty();
    const bool viewport_pending_before_enter = session.viewport_pending();
    if (!send_key(PLAINROOT_UI_KEY_ENTER, 0) ||
        session.dirty() != dirty_before_enter ||
        session.viewport_pending() != viewport_pending_before_enter ||
        session.viewport_text() != viewport_before) {
      fail("enter_inside_window_was_not_consumed");
      return;
    }
    if (!send_key(PLAINROOT_UI_KEY_ENTER, PLAINROOT_UI_MODIFIER_SHIFT) ||
        session.dirty() != dirty_before_enter ||
        session.viewport_pending() != viewport_pending_before_enter ||
        session.viewport_text() != viewport_before) {
      fail("shift_enter_inside_window_was_not_consumed");
      return;
    }
    const std::size_t row_start = opened.profile_line_window_row_start;
    const bool replace_in_place =
        opened.profile_line_window_wait_for_post_edit_source_bidi;
    std::size_t edit_cursor =
        row_start + profile_grapheme_midpoint(line);
    std::size_t edit_selection_end = edit_cursor;
    if (replace_in_place) {
      const std::size_t midpoint = edit_cursor - row_start;
      std::size_t replacement = line.find(' ', midpoint);
      if (replacement == std::string_view::npos && midpoint != 0)
        replacement = line.rfind(' ', midpoint - 1);
      if (replacement == std::string_view::npos) {
        fail("in_place_edit_target_unavailable");
        return;
      }
      edit_cursor = row_start + replacement;
      edit_selection_end = edit_cursor + 1;
    }
    opened.profile_line_window_original_view = viewport_before;
    opened.profile_line_window_expected_cursor =
        edit_selection_end + (replace_in_place ? 0 : 1);
    if (!set_selection_range(edit_cursor, edit_selection_end)) {
      fail("edit_selection_failed");
      return;
    }
    prototype::DocumentSelection document_selection{};
    if (!session.document_selection(&document_selection)) {
      fail("edit_source_offset_unavailable");
      return;
    }
    opened.profile_line_window_expected_insert_offset =
        std::min(document_selection.anchor, document_selection.cursor);
    try {
      opened.profile_line_window_expected_view = viewport_before;
      if (replace_in_place)
        opened.profile_line_window_expected_view[edit_cursor] = 'z';
      else
        opened.profile_line_window_expected_view.insert(edit_cursor, "z");
      if (line.size() ==
              prototype::LargeDocumentSession::kMaximumEditableLineBytes &&
          opened.profile_line_window_expected_view.size() >
              opened.profile_line_window_row_start + line.size()) {
        // The active source window stays capped at 6 KiB; the old last byte
        // moves beyond this view while following rows retain their contents.
        opened.profile_line_window_expected_view.erase(
            opened.profile_line_window_row_start + line.size(), 1);
      }
    } catch (...) {
      fail("edit_expectation_allocation_failed");
      return;
    }
    if (plainroot_ui_widget_accessibility_perform_action_v1(
            text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS) !=
        PLAINROOT_UI_RESULT_OK) {
      fail("edit_focus_failed");
      return;
    }
    begin_action();
    const auto edit_result =
        plainroot_ui_context_insert_text_v1(context_, "z", 1);
    if (edit_result != PLAINROOT_UI_RESULT_OK ||
        !session.operation_pending()) {
      fail("text_input_did_not_request_edit");
      return;
    }
    opened.profile_line_window_phase = Phase::waiting_for_edit;
    return;
  }

  case Phase::waiting_for_edit: {
    if (session.operation_pending() || session.viewport_pending())
      return;
    const Selection selection = session.selection();
    const std::string &actual_view = session.viewport_text();
    const bool dirty = session.dirty();
    const bool window_active =
        session.line_window_active_at(opened.profile_line_window_row_start);
    std::size_t clipped_bytes = 0;
    bool suffix_compared = false;
    bool view_matches = viewport_matches_profile_snapshot(
        session, opened.profile_line_window_expected_view);
    if (!view_matches && window_active)
      view_matches = viewport_matches_right_clipped_profile_line(
          session, opened.profile_line_window_expected_view,
          opened.profile_line_window_row_start, 4, &clipped_bytes,
          &suffix_compared);
    if (!dirty ||
        !window_active || !view_matches ||
        selection.anchor != opened.profile_line_window_expected_cursor ||
        selection.cursor != opened.profile_line_window_expected_cursor) {
      std::size_t first_difference = 0;
      const std::size_t common = std::min(
          actual_view.size(), opened.profile_line_window_expected_view.size());
      while (first_difference < common &&
             actual_view[first_difference] ==
                 opened.profile_line_window_expected_view[first_difference])
        ++first_difference;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile edit-state dirty=%u "
                   "window_active=%u view_matches=%u actual_bytes=%zu "
                   "expected_bytes=%zu first_difference=%zu "
                   "actual_cursor=%zu expected_cursor=%zu\n",
                   dirty ? 1U : 0U, window_active ? 1U : 0U,
                   view_matches ? 1U : 0U, actual_view.size(),
                   opened.profile_line_window_expected_view.size(),
                   first_difference, selection.cursor,
                   opened.profile_line_window_expected_cursor);
      fail("edited_window_mismatch");
      return;
    }
    if (clipped_bytes != 0) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=edit-window-clipped clipped_bytes=%zu "
                   "suffix_compared=%u valid_utf8=1\n",
                   clipped_bytes, suffix_compared ? 1U : 0U);
      opened.profile_line_window_expected_view = actual_view;
    }
    log_step("edit", session.viewport_text().size());
    begin_action();
    activate_button(undo_button_);
    if (!session.operation_pending()) {
      fail("undo_was_not_queued");
      return;
    }
    opened.profile_line_window_phase = Phase::waiting_for_undo;
    return;
  }

  case Phase::waiting_for_undo: {
    if (session.operation_pending() || session.viewport_pending())
      return;
    const Selection selection = session.selection();
    const bool dirty = session.dirty();
    const bool window_active =
        session.line_window_active_at(opened.profile_line_window_row_start);
    const bool view_matches = viewport_matches_profile_snapshot(
        session, opened.profile_line_window_original_view);
    const std::size_t expected_undo_cursor =
        opened.profile_line_window_wait_for_post_edit_source_bidi
            ? opened.profile_line_window_expected_cursor
            : opened.profile_line_window_expected_cursor - 1;
    const bool selection_matches =
        selection.anchor == expected_undo_cursor &&
        selection.cursor == expected_undo_cursor;
    if (!dirty || !window_active || !view_matches || !selection_matches) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile undo-state dirty=%u "
                   "window_active=%u view_matches=%u selection_matches=%u "
                   "viewport_bytes=%zu expected_bytes=%zu anchor=%zu "
                   "cursor=%zu expected_cursor=%zu index_complete=%u\n",
                   dirty ? 1U : 0U, window_active ? 1U : 0U,
                   view_matches ? 1U : 0U, selection_matches ? 1U : 0U,
                   session.viewport_text().size(),
                   opened.profile_line_window_original_view.size(),
                   selection.anchor, selection.cursor, expected_undo_cursor,
                   session.progress().index_complete ? 1U : 0U);
      fail("undo_state_mismatch");
      return;
    }
    log_step("undo", session.viewport_text().size());
    begin_action();
    activate_button(redo_button_);
    if (!session.operation_pending()) {
      fail("redo_was_not_queued");
      return;
    }
    opened.profile_line_window_phase = Phase::waiting_for_redo;
    return;
  }

  case Phase::waiting_for_redo: {
    if (session.operation_pending() || session.viewport_pending())
      return;
    const Selection selection = session.selection();
    if (!session.dirty() ||
        !session.line_window_active_at(opened.profile_line_window_row_start) ||
        !viewport_matches_profile_snapshot(
            session, opened.profile_line_window_expected_view) ||
        selection.anchor != opened.profile_line_window_expected_cursor ||
        selection.cursor != opened.profile_line_window_expected_cursor) {
      fail("redo_state_mismatch");
      return;
    }
    log_step("redo", session.viewport_text().size());
    begin_action();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile save-memory "
                 "stage=same-path event=start\n");
    try {
      large_document_save_profile_ =
          std::make_unique<LargeDocumentSaveResponsivenessProbe>();
    } catch (...) {
      fail("save_responsiveness_probe_allocation_failed");
      return;
    }
    // Large-file atomic saves can finish in well under the probe's default
    // 250 ms interval. The save, conflict, and overwrite sequence can also be
    // shorter than a 25 ms interval on local NVMe storage, so sample every
    // 5 ms to retain enough event-loop callbacks for a useful profile result.
    if (!large_document_save_profile_->start(
            application_, std::chrono::milliseconds(5))) {
      fail("save_responsiveness_probe_start_failed");
      return;
    }
    save(false);
    if (!session.save_pending()) {
      fail("save_was_not_queued");
      return;
    }
    opened.profile_line_window_phase = Phase::waiting_for_save;
    return;
  }

  case Phase::waiting_for_save: {
    if (session.save_pending() || session.operation_pending())
      return;
    const Selection selection = session.selection();
    if (session.dirty()) {
      fail("save_completed_without_clean_document");
      return;
    }
    if (!session.line_window_active_at(opened.profile_line_window_row_start) ||
        !viewport_matches_profile_snapshot(
            session, opened.profile_line_window_expected_view) ||
        selection.anchor != opened.profile_line_window_expected_cursor ||
        selection.cursor != opened.profile_line_window_expected_cursor) {
      fail("saved_view_state_mismatch");
      return;
    }
    log_step("save", session.progress().source_size_bytes);
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile save-memory "
                 "stage=same-path event=complete\n");
    opened.profile_line_window_save_as_path =
        document_->path() + ".save-as-target";
    if (!file_contents_match(opened.profile_line_window_save_as_path,
                             kSaveAsConflictContents)) {
      fail("save_as_conflict_target_unavailable");
      return;
    }
    begin_action();
    if (!save_large_document_to(opened.profile_line_window_save_as_path,
                                false) ||
        !session.save_pending()) {
      fail("save_as_conflict_not_queued");
      return;
    }
    opened.profile_line_window_phase = Phase::waiting_for_conflict;
    return;
  }

  case Phase::waiting_for_conflict: {
    if (session.save_pending() || session.operation_pending())
      return;
    if (session.dirty() ||
        opened.pending_overwrite_path !=
            opened.profile_line_window_save_as_path ||
        !file_contents_match(opened.profile_line_window_save_as_path,
                             kSaveAsConflictContents) ||
        !session.line_window_active_at(opened.profile_line_window_row_start) ||
        !viewport_matches_profile_snapshot(
            session, opened.profile_line_window_expected_view)) {
      fail("save_as_conflict_state_mismatch");
      return;
    }
    log_step("save-conflict", session.progress().source_size_bytes);
    begin_action();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile save-memory "
                 "stage=overwrite event=start\n");
    // The interaction is confirmed separately in the live conflict test.
    if (!save_large_document_to(opened.pending_overwrite_path, true) ||
        !session.save_pending()) {
      fail("explicit_overwrite_not_queued");
      return;
    }
    opened.profile_line_window_phase = Phase::waiting_for_overwrite;
    return;
  }

  case Phase::waiting_for_overwrite: {
    if (session.save_pending() || session.operation_pending())
      return;
    const Selection selection = session.selection();
    if (session.dirty() || !opened.pending_overwrite_path.empty() ||
        document_->path() != opened.profile_line_window_save_as_path ||
        !session.line_window_active_at(opened.profile_line_window_row_start) ||
        !viewport_matches_profile_snapshot(
            session, opened.profile_line_window_expected_view) ||
        selection.anchor != opened.profile_line_window_expected_cursor ||
        selection.cursor != opened.profile_line_window_expected_cursor) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile overwrite-state "
                   "dirty=%u pending_overwrite=%u document_path_matches=%u "
                   "window_active=%u view_matches=%u anchor=%zu cursor=%zu "
                   "expected_cursor=%zu\n",
                   session.dirty() ? 1U : 0U,
                   opened.pending_overwrite_path.empty() ? 0U : 1U,
                   document_->path() == opened.profile_line_window_save_as_path
                       ? 1U
                       : 0U,
                   session.line_window_active_at(
                       opened.profile_line_window_row_start)
                       ? 1U
                       : 0U,
                   viewport_matches_profile_snapshot(
                       session, opened.profile_line_window_expected_view)
                       ? 1U
                       : 0U,
                   selection.anchor, selection.cursor,
                   opened.profile_line_window_expected_cursor);
      fail("explicit_overwrite_state_mismatch");
      return;
    }
    log_step("save-overwrite", session.progress().source_size_bytes);
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile save-memory "
                 "stage=overwrite event=complete\n");
    if (opened.profile_line_window_wait_for_index ||
        opened.profile_line_window_seek_enabled)
      begin_action();
    opened.profile_line_window_phase = Phase::waiting_for_save_probe_report;
    const auto report = [](void* user_data,
                           const LargeDocumentSaveResponsivenessProbe::Stats& stats) {
      auto* editor = static_cast<EditorUi*>(user_data);
      if (editor != nullptr)
        editor->complete_large_document_save_profile(stats);
    };
    if (large_document_save_profile_ == nullptr ||
        !large_document_save_profile_->stop_and_report(report, this))
      fail("save_responsiveness_probe_report_failed");
    return;
  }

  case Phase::waiting_for_save_probe_report:
    return;

  case Phase::waiting_for_index_completion: {
    if (opened.profile_line_window_wait_for_post_edit_source_bidi) {
      opened.profile_line_window_source_bidi_summary_installed = false;
      opened.profile_line_window_post_edit_source_bidi_started_at.reset();
    }
    const auto progress = session.progress();
    if (progress.failed) {
      fail("index_failed_after_edit_and_save");
      return;
    }
    if (!progress.index_complete)
      return;
    if (!progress.size_known || !progress.line_count_exact ||
        progress.bytes_scanned != progress.source_size_bytes) {
      fail("index_completion_metrics_inconsistent_after_edit_and_save");
      return;
    }
    log_step("index-after-edit", progress.bytes_scanned);
    if (opened.profile_line_window_seek_enabled) {
      update_large_document_line_seek_profile(opened, session);
      return;
    }
    opened.profile_line_window_phase = Phase::complete;
    opened.profile_line_window_started_at.reset();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile success=1 "
                 "edit=1 undo=1 redo=1 save=1 conflict=1 overwrite=1 "
                 "enter_guard=1 shift_enter_guard=1 save_responsiveness=1 "
                 "index_complete_after_edit=1 insert_at=%llu bytes_scanned=%llu "
                 "source_bytes=%llu lines=%llu\n",
                 static_cast<unsigned long long>(
                     opened.profile_line_window_expected_insert_offset),
                 static_cast<unsigned long long>(progress.bytes_scanned),
                 static_cast<unsigned long long>(progress.source_size_bytes),
                 static_cast<unsigned long long>(progress.known_line_starts));
    plainroot_toolkit_application_quit(application_);
    return;
  }

  case Phase::waiting_for_slider_seek:
  case Phase::waiting_for_slider_pointer:
  case Phase::waiting_for_post_edit_source_bidi:
  case Phase::waiting_for_pointer_caret:
  case Phase::waiting_for_pointer_drag:
    update_large_document_line_seek_profile(opened, session);
    return;

  case Phase::waiting_for_seek_baseline:
    return;

  case Phase::ready_for_line_seek:
    update_large_document_line_seek_profile(opened, session);
    return;

  case Phase::complete:
  case Phase::failed:
    return;
  }
}

} // namespace plainroot::editor
