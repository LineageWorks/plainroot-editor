#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/ui/widgets.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <functional>
#include <vector>

namespace plainroot::editor {
namespace {

using ProfileClock = prototype::LargeDocumentProfileClock;

void report_percentiles(const char* kind, std::vector<double> values) {
  if (values.empty()) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=interaction-percentiles "
                 "kind=%s samples=0\n",
                 kind);
    return;
  }
  std::sort(values.begin(), values.end());
  const auto at_percentile = [&values](std::size_t percentile) {
    const std::size_t rank =
        std::max<std::size_t>(1, (values.size() * percentile + 99) / 100);
    return values[rank - 1];
  };
  std::fprintf(stderr,
               "plainroot-editor-large-profile op=interaction-percentiles "
               "kind=%s samples=%zu p50_ms=%.3f p95_ms=%.3f "
               "p99_ms=%.3f max_ms=%.3f\n",
               kind, values.size(), at_percentile(50), at_percentile(95),
               at_percentile(99), values.back());
}

}  // namespace

bool EditorUi::try_log_large_document_memory_profile(
    std::string_view stage,
    const prototype::LargeDocumentSession& session) const {
  prototype::LargeDocumentMemoryProfile profile;
  if (session.try_memory_profile(&profile)) {
    prototype::log_large_document_memory_profile(stage, profile);
    return true;
  }
  std::fprintf(stderr,
               "plainroot-editor-large-profile "
               "op=memory-snapshot-deferred stage=%.*s "
               "reason=document-state-busy\n",
               static_cast<int>(stage.size()), stage.data());
  return false;
}

void EditorUi::advance_large_document_interaction_profile(
    OpenDocument& opened, prototype::LargeDocumentSession& session) {
  if (opened.profile_interaction_target == 0 ||
      !opened.profile_interaction_started ||
      opened.profile_interaction_action_active ||
      opened.profile_interaction_waiting_for_presentation)
    return;

  if (opened.profile_interaction_completed >=
      opened.profile_interaction_target) {
    (void)try_log_large_document_memory_profile(
        "interaction-complete", session);
    std::fprintf(
        stderr,
        "plainroot-editor-large-profile op=interaction-summary "
        "requested=%llu completed=%llu\n",
        static_cast<unsigned long long>(opened.profile_interaction_target),
        static_cast<unsigned long long>(opened.profile_interaction_completed));
    report_percentiles("navigation", opened.profile_interaction_navigation_ms);
    report_percentiles("edit", opened.profile_interaction_edit_ms);
    if (prototype::large_document_profile_presentations_enabled()) {
      report_percentiles("presented-navigation",
                         opened.profile_interaction_navigation_presented_ms);
      report_percentiles("presented-edit",
                         opened.profile_interaction_edit_presented_ms);
    }
    opened.profile_interaction_target = 0;
    const char* save_path =
        std::getenv("PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_INTERACTION_SAVE");
    if (session.progress().known_line_starts == 1 && save_path != nullptr &&
        *save_path != '\0') {
      if (save_large_document_to(save_path, false)) {
        opened.profile_interaction_waiting_for_save = true;
        return;
      }
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=interaction-save success=0\n");
    }
    plainroot_toolkit_application_quit(application_);
    return;
  }

  const auto now = ProfileClock::now();
  opened.profile_interaction_started_at = now;
  opened.profile_interaction_started_monotonic_ns =
      prototype::large_document_profile_monotonic_ns();
  opened.profile_interaction_action_active = true;
  opened.profile_interaction_is_navigation =
      opened.profile_interaction_completed % 2 == 0;
  opened.profile_interaction_view_ready = false;
  opened.profile_interaction_operation_ready = false;

  const bool single_line = session.progress().known_line_starts == 1;
  if (opened.profile_interaction_is_navigation) {
    if (single_line) {
      prototype::LineWindowSeekInfo info;
      auto status = prototype::RequestStatus::invalid_argument;
      if (session.line_window_seek_info(&info)) {
        constexpr auto window =
            prototype::LargeDocumentSource::kMaximumLineBytes;
        const std::array<std::uint64_t, 3> targets = {
            2 * window, info.byte_length / 2, info.byte_length - 2 * window};
        const auto target = targets[(opened.profile_interaction_completed / 2) %
                                    targets.size()];
        opened.profile_interaction_target_byte = target;
        status = session.seek_line_window(info.line_number, target);
        if (status == prototype::RequestStatus::queued)
          return;
      }
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=interaction-aborted "
                   "reason=horizontal_seek_rejected line=%llu status=%u\n",
                   static_cast<unsigned long long>(info.line_number),
                   static_cast<unsigned>(status));
      opened.profile_interaction_target = 0;
      opened.profile_interaction_action_active = false;
      plainroot_toolkit_application_quit(application_);
      return;
    }
    const auto progress = session.progress();
    const std::uint64_t maximum_first_line =
        progress.known_line_starts >
                prototype::LargeDocumentSession::kViewportLines
            ? progress.known_line_starts -
                  prototype::LargeDocumentSession::kViewportLines + 1
            : 1;
    std::uint64_t target_line = 0;
    if (opened.profile_interaction_insert_text.size() > 1) {
      constexpr std::uint64_t kProfileLineSpacing = 32;
      const std::uint64_t navigation_sample =
          opened.profile_interaction_completed / 2;
      const std::uint64_t navigation_count =
          (opened.profile_interaction_target + 1) / 2;
      const std::uint64_t region = navigation_sample % 3;
      const std::uint64_t region_sample = navigation_sample / 3;
      const std::uint64_t region_count =
          (navigation_count + 2 - region) / 3;
      const std::uint64_t region_span =
          region_count * kProfileLineSpacing;
      if (region == 0) {
        target_line = 1 + region_sample * kProfileLineSpacing;
      } else if (region == 1) {
        const std::uint64_t middle = maximum_first_line / 2;
        const std::uint64_t start =
            middle > region_span / 2 ? middle - region_span / 2 : 1;
        target_line = start + region_sample * kProfileLineSpacing;
      } else {
        const std::uint64_t start =
            maximum_first_line > region_span
                ? maximum_first_line - region_span + 1
                : 1;
        target_line = start + region_sample * kProfileLineSpacing;
      }
    } else {
      const std::array<std::uint64_t, 3> targets = {
          1, std::max<std::uint64_t>(1, maximum_first_line / 2),
          maximum_first_line};
      for (std::size_t offset = 0; offset < targets.size(); ++offset) {
        const auto index =
            (opened.profile_interaction_completed / 2 + offset) %
            targets.size();
        if (targets[index] != session.first_line()) {
          target_line = targets[index];
          break;
        }
      }
    }
    if (target_line == 0) {
      opened.profile_interaction_action_active = false;
      opened.profile_interaction_started_at.reset();
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=interaction-aborted "
                   "reason=fixture_has_no_distinct_navigation_target\n");
      opened.profile_interaction_target = 0;
      plainroot_toolkit_application_quit(application_);
      return;
    }

    opened.profile_interaction_target_line = target_line;
    opened.profile_navigation_started_at = now;
    opened.profile_navigation_target_line = target_line;
    if (session.navigate_to_line(target_line) !=
        prototype::RequestStatus::queued) {
      opened.profile_navigation_started_at.reset();
      opened.profile_navigation_target_line = 0;
      opened.profile_interaction_action_active = false;
      opened.profile_interaction_started_at.reset();
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=interaction-aborted "
                   "reason=navigation_request_rejected\n");
      opened.profile_interaction_target = 0;
      plainroot_toolkit_application_quit(application_);
    }
    return;
  }

  (void)plainroot_ui_widget_accessibility_perform_action_v1(
      text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
  if (single_line) {
    const auto size = session.viewport_text().size();
    const auto cursor = session.selection().cursor;
    const auto bytes = opened.profile_interaction_insert_text.size();
    if (cursor > size || bytes > size - cursor ||
        plainroot_ui_text_area_set_selection_v1(text_area_, cursor,
                                               cursor + bytes) !=
            PLAINROOT_UI_RESULT_OK) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=interaction-aborted "
                   "reason=horizontal_edit_selection_rejected\n");
      opened.profile_interaction_target = 0;
      opened.profile_interaction_action_active = false;
      plainroot_toolkit_application_quit(application_);
      return;
    }
    session.set_selection({cursor, cursor + bytes});
    // Alternate the replacement so revisiting an offset always changes it.
    const char current = session.viewport_text()[cursor];
    opened.profile_interaction_insert_text.assign(bytes,
                                                  current == 'x' ? 'y' : 'x');
  }
  const auto& before = session.viewport_text();
  const auto selection = session.selection();
  const auto begin = std::min(selection.anchor, selection.cursor);
  const auto end = std::max(selection.anchor, selection.cursor);
  if (end > before.size()) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=interaction-aborted "
                 "reason=invalid_profile_selection\n");
    opened.profile_interaction_target = 0;
    opened.profile_interaction_action_active = false;
    plainroot_toolkit_application_quit(application_);
    return;
  }
  try {
    opened.profile_interaction_expected_view.assign(before.data(), begin);
    opened.profile_interaction_expected_view.append(
        opened.profile_interaction_insert_text);
    opened.profile_interaction_expected_view.append(before.data() + end,
                                                   before.size() - end);
  } catch (...) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=interaction-aborted "
                 "reason=profile_storage_allocation_failed\n");
    opened.profile_interaction_target = 0;
    opened.profile_interaction_action_active = false;
    plainroot_toolkit_application_quit(application_);
    return;
  }
  const auto edit_submit_started = ProfileClock::now();
  plainroot_ui_result_v1 insert_result = PLAINROOT_UI_RESULT_OK;
  const auto burst_chars = prototype::large_document_profile_burst_chars();
  if (burst_chars == 0) {
    insert_result = plainroot_ui_context_insert_text_v1(
        context_, opened.profile_interaction_insert_text.data(),
        static_cast<std::uint32_t>(
            opened.profile_interaction_insert_text.size()));
  } else {
    const char character = 'x';
    for (std::uint32_t index = 0; index < burst_chars &&
                                  insert_result == PLAINROOT_UI_RESULT_OK;
         ++index)
      insert_result =
          plainroot_ui_context_insert_text_v1(context_, &character, 1);
  }
  const auto edit_submitted_at = ProfileClock::now();
  std::fprintf(stderr,
               "plainroot-editor-large-profile op=edit-submit "
               "elapsed_ms=%.3f\n",
               std::chrono::duration<double, std::milli>(
                   edit_submitted_at - edit_submit_started)
                   .count());
  if (insert_result != PLAINROOT_UI_RESULT_OK || !session.operation_pending()) {
    opened.profile_interaction_action_active = false;
    opened.profile_interaction_started_at.reset();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=interaction-aborted "
                 "reason=edit_input_rejected result=%u\n",
                 static_cast<unsigned>(insert_result));
    opened.profile_interaction_target = 0;
    plainroot_toolkit_application_quit(application_);
    return;
  }
}

void EditorUi::update_large_document_interaction_profile(
    OpenDocument& opened, prototype::LargeDocumentSession& session,
    const prototype::SessionUpdate* update) {
  if (opened.profile_interaction_waiting_for_save) {
    if (update != nullptr && update->save_finished) {
      opened.profile_interaction_waiting_for_save = false;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=interaction-save success=%u\n",
                   update->operation_succeeded ? 1U : 0U);
      plainroot_toolkit_application_quit(application_);
    }
    return;
  }
  if (opened.profile_interaction_waiting_for_presentation) return;
  if (opened.profile_history_target != 0 ||
      opened.profile_history_started) {
    update_large_document_history_profile(opened, session, update);
    return;
  }
  if (prototype::large_document_profile_pending_view_edit()) {
    update_large_document_pending_view_edit_profile(opened, session, update);
    return;
  }
  if (opened.profile_interaction_target == 0) return;

  if (!opened.profile_interaction_started) {
    const auto progress = session.progress();
    if (progress.failed) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=interaction-aborted "
                   "reason=document_index_failed\n");
      opened.profile_interaction_target = 0;
      plainroot_toolkit_application_quit(application_);
      return;
    }
    if (!progress.index_complete || !session.viewport_ready()) return;
    const bool single_line = progress.known_line_starts == 1;
    if (single_line && session.viewport_pending()) return;
    if (!progress.line_count_exact ||
        (single_line
             ? progress.source_size_bytes <
                   8 * prototype::LargeDocumentSource::kMaximumLineBytes ||
                   prototype::large_document_profile_burst_chars() != 0
             : progress.known_line_starts <=
                   prototype::LargeDocumentSession::kViewportLines)) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=interaction-aborted "
                   "reason=fixture_has_insufficient_lines lines=%llu\n",
                   static_cast<unsigned long long>(progress.known_line_starts));
      opened.profile_interaction_target = 0;
      plainroot_toolkit_application_quit(application_);
      return;
    }
    prototype::LineWindowSeekInfo seek_info;
    if (single_line && !session.line_window_seek_info(&seek_info) &&
        session.navigate_line_window(session.selection().cursor, 0) ==
            prototype::RequestStatus::queued)
      return;
    opened.profile_interaction_started = true;
    try {
      const auto edit_bytes = prototype::large_document_profile_edit_bytes();
      if (edit_bytes == 0) {
        std::fprintf(stderr,
                     "plainroot-editor-large-profile op=interaction-aborted "
                     "reason=invalid_edit_bytes maximum=4096\n");
        opened.profile_interaction_target = 0;
        plainroot_toolkit_application_quit(application_);
        return;
      }
      if (!single_line && edit_bytes > 1) {
        const std::uint64_t maximum_first_line =
            progress.known_line_starts >
                    prototype::LargeDocumentSession::kViewportLines
                ? progress.known_line_starts -
                      prototype::LargeDocumentSession::kViewportLines + 1
                : 1;
        const std::uint64_t navigation_count =
            (opened.profile_interaction_target + 1) / 2;
        const std::uint64_t largest_region_samples =
            (navigation_count + 2) / 3;
        const std::uint64_t required_lines =
            largest_region_samples * 2 * 32 + 32;
        if (maximum_first_line < required_lines) {
          std::fprintf(
              stderr,
              "plainroot-editor-large-profile op=interaction-aborted "
              "reason=fixture_has_insufficient_distinct_rows lines=%llu "
              "required=%llu\n",
              static_cast<unsigned long long>(progress.known_line_starts),
              static_cast<unsigned long long>(required_lines));
          opened.profile_interaction_target = 0;
          plainroot_toolkit_application_quit(application_);
          return;
        }
      }
      const auto burst_chars =
          prototype::large_document_profile_burst_chars();
      opened.profile_interaction_insert_text.assign(
          burst_chars == 0 ? edit_bytes : burst_chars, 'x');
      const auto reserve_count =
          static_cast<std::size_t>((opened.profile_interaction_target + 1) / 2);
      opened.profile_interaction_navigation_ms.reserve(reserve_count);
      opened.profile_interaction_edit_ms.reserve(
          static_cast<std::size_t>(opened.profile_interaction_target / 2));
    } catch (...) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=interaction-aborted "
                   "reason=profile_storage_allocation_failed\n");
      opened.profile_interaction_target = 0;
      plainroot_toolkit_application_quit(application_);
      return;
    }
    std::fprintf(
        stderr,
        "plainroot-editor-large-profile op=interaction-start "
        "requested=%llu lines=%llu source_bytes=%llu edit_bytes=%zu\n",
        static_cast<unsigned long long>(opened.profile_interaction_target),
        static_cast<unsigned long long>(progress.known_line_starts),
        static_cast<unsigned long long>(progress.source_size_bytes),
        opened.profile_interaction_insert_text.size());
    advance_large_document_interaction_profile(opened, session);
    return;
  }

  if (update == nullptr || !opened.profile_interaction_action_active) return;
  if (update->source_failed || update->viewport_failed ||
      (update->operation_finished &&
       update->operation == prototype::CompletionKind::edit &&
       !update->operation_succeeded)) {
    std::fprintf(
        stderr,
        "plainroot-editor-large-profile op=interaction-aborted "
        "sample=%llu reason=operation_failed\n",
        static_cast<unsigned long long>(opened.profile_interaction_completed));
    opened.profile_interaction_target = 0;
    opened.profile_interaction_action_active = false;
    opened.profile_interaction_started_at.reset();
    plainroot_toolkit_application_quit(application_);
    return;
  }

  if (opened.profile_interaction_is_navigation) {
    if (session.progress().known_line_starts == 1) {
      prototype::LineWindowSeekInfo info;
      if (update->viewport_changed && session.line_window_seek_info(&info) &&
          info.window_length != 0 &&
          info.cursor_offset == opened.profile_interaction_target_byte)
        opened.profile_interaction_view_ready = true;
    } else if (update->viewport_changed &&
               session.first_line() == opened.profile_interaction_target_line) {
      opened.profile_interaction_view_ready = true;
    }
  } else {
    if (update->viewport_changed) opened.profile_interaction_view_ready = true;
    if (update->operation_finished &&
        update->operation == prototype::CompletionKind::edit &&
        !update->preserve_optimistic_edit)
      opened.profile_interaction_operation_ready = true;
  }

  const bool action_finished =
      opened.profile_interaction_is_navigation
          ? opened.profile_interaction_view_ready
          : opened.profile_interaction_view_ready &&
                opened.profile_interaction_operation_ready;
  if (!action_finished || !opened.profile_interaction_started_at) return;

  const auto now = ProfileClock::now();
  const auto elapsed = std::chrono::duration<double, std::milli>(
      now - *opened.profile_interaction_started_at);
  const auto steady_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             now.time_since_epoch())
                             .count();
  const char* kind =
      opened.profile_interaction_is_navigation ? "navigation" : "edit";
  const bool edit_matches =
      opened.profile_interaction_is_navigation ||
      session.viewport_text() == opened.profile_interaction_expected_view;
  std::fprintf(
      stderr,
      "plainroot-editor-large-profile op=interaction-sample "
      "sample=%llu kind=%s elapsed_ms=%.3f steady_ns=%llu "
      "line=%llu source_bytes=%llu edit_bytes=%zu success=%u\n",
      static_cast<unsigned long long>(opened.profile_interaction_completed),
      kind, elapsed.count(), static_cast<unsigned long long>(steady_ns),
      static_cast<unsigned long long>(session.first_line()),
      static_cast<unsigned long long>(session.progress().source_size_bytes),
      opened.profile_interaction_is_navigation
          ? 0
          : opened.profile_interaction_insert_text.size(),
      edit_matches ? 1U : 0U);
  if (!edit_matches) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=interaction-aborted "
                 "sample=%llu reason=final_viewport_mismatch\n",
                 static_cast<unsigned long long>(
                     opened.profile_interaction_completed));
    opened.profile_interaction_target = 0;
    opened.profile_interaction_action_active = false;
    plainroot_toolkit_application_quit(application_);
    return;
  }
  const char* trace_commands = std::getenv("PLAINROOT_PROFILE_RENDER_COMMAND_DIFF");
  if (!opened.profile_interaction_is_navigation &&
      session.progress().known_line_starts == 1 && trace_commands != nullptr &&
      std::string_view(trace_commands) == "1") {
    const std::string_view viewport = session.viewport_text();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=interaction-edit-fingerprint "
                 "sample=%llu bytes=%zu fingerprint=%zx\n",
                 static_cast<unsigned long long>(
                     opened.profile_interaction_completed + 1),
                 viewport.size(), std::hash<std::string_view>{}(viewport));
  }
  try {
    auto& samples = opened.profile_interaction_is_navigation
                        ? opened.profile_interaction_navigation_ms
                        : opened.profile_interaction_edit_ms;
    samples.push_back(elapsed.count());
  } catch (...) {
    // Keep profiling best-effort if the process is under memory pressure.
  }

  if (prototype::large_document_profile_presentations_enabled()) {
    plainroot_toolkit_window_state_v1 state{};
    state.struct_size = sizeof(state);
    if (window_ != nullptr &&
        plainroot_toolkit_window_get_state(window_, &state) ==
            PLAINROOT_TOOLKIT_RESULT_OK &&
        (state.flags &
         PLAINROOT_TOOLKIT_WINDOW_PRESENTATION_FEEDBACK_AVAILABLE) != 0) {
      opened.profile_interaction_presentation_baseline =
          plainroot_toolkit_window_last_frame_sequence_v1(window_);
      opened.profile_interaction_waiting_for_presentation = true;
      opened.profile_interaction_action_active = false;
      return;
    }
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=interaction-presentation-unavailable sample=%llu\n",
                 static_cast<unsigned long long>(
                     opened.profile_interaction_completed + 1));
  }

  opened.profile_interaction_completed++;
  opened.profile_interaction_target_line = 0;
  opened.profile_interaction_action_active = false;
  opened.profile_interaction_started_at.reset();
  opened.profile_interaction_started_monotonic_ns = 0;
  advance_large_document_interaction_profile(opened, session);
}

}  // namespace plainroot::editor
