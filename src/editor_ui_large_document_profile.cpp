#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/ui/widgets.h>

#include <algorithm>
#include <array>
#include <cstdio>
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

void EditorUi::advance_large_document_interaction_profile(
    OpenDocument& opened, prototype::LargeDocumentSession& session) {
  if (opened.profile_interaction_target == 0 ||
      !opened.profile_interaction_started ||
      opened.profile_interaction_action_active)
    return;

  if (opened.profile_interaction_completed >=
      opened.profile_interaction_target) {
    std::fprintf(
        stderr,
        "plainroot-editor-large-profile op=interaction-summary "
        "requested=%llu completed=%llu\n",
        static_cast<unsigned long long>(opened.profile_interaction_target),
        static_cast<unsigned long long>(opened.profile_interaction_completed));
    report_percentiles("navigation", opened.profile_interaction_navigation_ms);
    report_percentiles("edit", opened.profile_interaction_edit_ms);
    opened.profile_interaction_target = 0;
    plainroot_toolkit_application_quit(application_);
    return;
  }

  const auto now = ProfileClock::now();
  opened.profile_interaction_started_at = now;
  opened.profile_interaction_action_active = true;
  opened.profile_interaction_is_navigation =
      opened.profile_interaction_completed % 2 == 0;
  opened.profile_interaction_view_ready = false;
  opened.profile_interaction_operation_ready = false;

  if (opened.profile_interaction_is_navigation) {
    const auto progress = session.progress();
    const std::uint64_t maximum_first_line =
        progress.known_line_starts >
                prototype::LargeDocumentSession::kViewportLines
            ? progress.known_line_starts -
                  prototype::LargeDocumentSession::kViewportLines + 1
            : 1;
    const std::array<std::uint64_t, 3> targets = {
        1, std::max<std::uint64_t>(1, maximum_first_line / 2),
        maximum_first_line};
    std::uint64_t target_line = 0;
    for (std::size_t offset = 0; offset < targets.size(); ++offset) {
      const auto index =
          (opened.profile_interaction_completed / 2 + offset) % targets.size();
      if (targets[index] != session.first_line()) {
        target_line = targets[index];
        break;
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
  const auto insert_result =
      plainroot_ui_context_insert_text_v1(context_, "x", 1);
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
    if (!progress.line_count_exact ||
        progress.known_line_starts <=
            prototype::LargeDocumentSession::kViewportLines) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=interaction-aborted "
                   "reason=fixture_has_insufficient_lines lines=%llu\n",
                   static_cast<unsigned long long>(progress.known_line_starts));
      opened.profile_interaction_target = 0;
      plainroot_toolkit_application_quit(application_);
      return;
    }
    opened.profile_interaction_started = true;
    try {
      const auto reserve_count =
          static_cast<std::size_t>((opened.profile_interaction_target + 1) / 2);
      opened.profile_interaction_navigation_ms.reserve(reserve_count);
      opened.profile_interaction_edit_ms.reserve(
          static_cast<std::size_t>(opened.profile_interaction_target / 2));
    } catch (...) {
      // Missing profile storage must not prevent the editor from opening.
    }
    std::fprintf(
        stderr,
        "plainroot-editor-large-profile op=interaction-start "
        "requested=%llu lines=%llu source_bytes=%llu\n",
        static_cast<unsigned long long>(opened.profile_interaction_target),
        static_cast<unsigned long long>(progress.known_line_starts),
        static_cast<unsigned long long>(progress.source_size_bytes));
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
    if (update->viewport_changed &&
        session.first_line() == opened.profile_interaction_target_line)
      opened.profile_interaction_view_ready = true;
  } else {
    if (update->viewport_changed) opened.profile_interaction_view_ready = true;
    if (update->operation_finished &&
        update->operation == prototype::CompletionKind::edit)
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
  std::fprintf(
      stderr,
      "plainroot-editor-large-profile op=interaction-sample "
      "sample=%llu kind=%s elapsed_ms=%.3f steady_ns=%llu "
      "line=%llu source_bytes=%llu success=1\n",
      static_cast<unsigned long long>(opened.profile_interaction_completed),
      kind, elapsed.count(), static_cast<unsigned long long>(steady_ns),
      static_cast<unsigned long long>(session.first_line()),
      static_cast<unsigned long long>(session.progress().source_size_bytes));
  try {
    auto& samples = opened.profile_interaction_is_navigation
                        ? opened.profile_interaction_navigation_ms
                        : opened.profile_interaction_edit_ms;
    samples.push_back(elapsed.count());
  } catch (...) {
    // Keep profiling best-effort if the process is under memory pressure.
  }

  opened.profile_interaction_completed++;
  opened.profile_interaction_target_line = 0;
  opened.profile_interaction_action_active = false;
  opened.profile_interaction_started_at.reset();
  advance_large_document_interaction_profile(opened, session);
}

}  // namespace plainroot::editor
