#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/ui/widgets.h>

#include <algorithm>
#include <cstdio>
#include <vector>

namespace plainroot::editor {
namespace {

using ProfileClock = prototype::LargeDocumentProfileClock;

std::uint64_t steady_nanoseconds(ProfileClock::time_point time) {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          time.time_since_epoch())
          .count());
}

void report_percentiles(const std::vector<double>& samples) {
  if (samples.empty()) return;
  std::vector<double> sorted = samples;
  std::sort(sorted.begin(), sorted.end());
  const auto percentile = [&sorted](std::size_t value) {
    const std::size_t rank =
        std::max<std::size_t>(1, (sorted.size() * value + 99) / 100);
    return sorted[rank - 1];
  };
  std::fprintf(stderr,
               "plainroot-editor-large-profile "
               "op=search-cancel-ui-summary samples=%zu p50_ms=%.3f "
               "p95_ms=%.3f p99_ms=%.3f max_ms=%.3f\n",
               sorted.size(), percentile(50), percentile(95),
               percentile(99), sorted.back());
}

}  // namespace

void EditorUi::advance_large_document_search_cancel_profile(
    OpenDocument& opened, prototype::LargeDocumentSession& session) {
  const auto progress = session.progress();
  if (!progress.index_complete || !session.viewport_ready() ||
      session.viewport_pending() || session.search_pending() ||
      session.operation_pending() ||
      session.save_pending())
    return;

  opened.profile_search_cancel_started = true;
  if (!opened.profile_search_cancel_dialog_open) {
    show_find_dialog();
    opened.profile_search_cancel_dialog_open = true;
  }
  constexpr char needle[] = "PLAINROOT_PROFILE_NO_MATCH_CANCEL_SEARCH_7D3C91A2";
  if (plainroot_ui_widget_set_text_v1(
          find_field_, needle, static_cast<std::uint32_t>(sizeof(needle) - 1)) !=
      PLAINROOT_UI_RESULT_OK) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=search-cancel-profile-failed reason=set-search-text\n");
    opened.profile_search_cancel_target = 0;
    (void)plainroot_ui_context_dismiss_modal_v1(context_);
    return;
  }

  button_activated(this, find_next_button_);
  if (!session.search_cancellable()) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=search-cancel-profile-failed reason=search-not-queued\n");
    opened.profile_search_cancel_target = 0;
    (void)plainroot_ui_context_dismiss_modal_v1(context_);
    return;
  }
  opened.profile_search_cancel_in_flight = true;
  std::fprintf(stderr,
               "plainroot-editor-large-profile op=search-cancel-start "
               "sample=%u requested=%u source_bytes=%llu\n",
               opened.profile_search_cancel_completed + 1,
               opened.profile_search_cancel_target,
               static_cast<unsigned long long>(progress.source_size_bytes));
}

void EditorUi::update_large_document_search_cancel_profile(
    OpenDocument& opened, prototype::LargeDocumentSession& session,
    const prototype::SessionUpdate* update) {
  if (opened.profile_search_cancel_target == 0 ||
      &opened != active_open_document_)
    return;

  if (update != nullptr && update->find_finished &&
      opened.profile_search_cancel_in_flight) {
    const auto completed_at = ProfileClock::now();
    const bool cancelled =
        update->source_error == prototype::SourceError::cancelled;
    opened.profile_search_cancel_ui_completion_monotonic_ns =
        prototype::large_document_profile_monotonic_ns();
    if (opened.profile_search_cancel_requested_at.has_value()) {
      const double elapsed_ms = std::chrono::duration<double, std::milli>(
                                    completed_at -
                                    *opened.profile_search_cancel_requested_at)
                                    .count();
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=search-cancel-ui-completion sample=%u "
                   "steady_ns=%llu latency_ms=%.3f outcome=%s\n",
                   opened.profile_search_cancel_completed + 1,
                   static_cast<unsigned long long>(
                       steady_nanoseconds(completed_at)),
                   elapsed_ms, cancelled ? "cancelled" : "completed");
      if (cancelled) {
        opened.profile_search_cancel_ui_ms.push_back(elapsed_ms);
        ++opened.profile_search_cancel_completed;
      }
      opened.profile_search_cancel_requested_at.reset();
      opened.profile_search_cancel_requested = false;
    } else {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=search-cancel-profile-failed "
                   "reason=search-finished-before-cancel outcome=%s\n",
                   cancelled ? "cancelled" : "completed");
      opened.profile_search_cancel_target = 0;
      opened.profile_search_cancel_in_flight = false;
      return;
    }

    opened.profile_search_cancel_in_flight = false;
    if (!cancelled) {
      opened.profile_search_cancel_target = 0;
      report_percentiles(opened.profile_search_cancel_ui_ms);
      return;
    }

    bool waiting_for_presentation = false;
    if (prototype::large_document_profile_presentations_enabled()) {
      plainroot_toolkit_window_state_v1 state{};
      state.struct_size = sizeof(state);
      if (window_ != nullptr &&
          plainroot_toolkit_window_get_state(window_, &state) ==
              PLAINROOT_TOOLKIT_RESULT_OK &&
          (state.flags &
           PLAINROOT_TOOLKIT_WINDOW_PRESENTATION_FEEDBACK_AVAILABLE) != 0) {
        opened.profile_search_cancel_presentation_baseline =
            plainroot_toolkit_window_last_frame_sequence_v1(window_);
        opened.profile_search_cancel_waiting_for_presentation = true;
        waiting_for_presentation = true;
      } else {
        std::fprintf(stderr,
                     "plainroot-editor-large-profile "
                     "op=search-cancel-presentation-unavailable "
                     "sample=%u\n",
                     opened.profile_search_cancel_completed);
      }
    }
    if (opened.profile_search_cancel_completed >=
        opened.profile_search_cancel_target) {
      report_percentiles(opened.profile_search_cancel_ui_ms);
      if (!waiting_for_presentation)
        opened.profile_search_cancel_target = 0;
      return;
    }
    if (waiting_for_presentation) return;
    advance_large_document_search_cancel_profile(opened, session);
    return;
  }

  if (!opened.profile_search_cancel_started) {
    advance_large_document_search_cancel_profile(opened, session);
    return;
  }
  if (!opened.profile_search_cancel_in_flight ||
      opened.profile_search_cancel_requested ||
      !session.search_cancellable())
    return;

  const auto progress = session.progress();
  constexpr std::uint64_t kCancelAfterScannedBytes = 16 * 1024 * 1024;
  if (!progress.search_active ||
      progress.search_bytes_scanned < kCancelAfterScannedBytes)
    return;

  const auto requested_at = ProfileClock::now();
  opened.profile_search_cancel_requested_at = requested_at;
  opened.profile_search_cancel_request_monotonic_ns =
      prototype::large_document_profile_monotonic_ns();
  opened.profile_search_cancel_requested = true;
  std::fprintf(stderr,
               "plainroot-editor-large-profile op=search-cancel-request "
               "sample=%u steady_ns=%llu scanned_bytes=%llu\n",
               opened.profile_search_cancel_completed + 1,
               static_cast<unsigned long long>(steady_nanoseconds(requested_at)),
               static_cast<unsigned long long>(progress.search_bytes_scanned));
  button_activated(this, find_cancel_search_button_);
}

}  // namespace plainroot::editor
