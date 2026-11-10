#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <algorithm>
#include <cstdio>
#include <limits>

namespace plainroot::editor {

void EditorUi::presentation_feedback_received(
    void* user_data, plainroot_toolkit_window* window,
    const plainroot_toolkit_presentation_feedback_v1* feedback) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr || window != self->window_ || feedback == nullptr)
    return;
  self->handle_large_document_presentation_feedback(*feedback);
}

void EditorUi::handle_large_document_presentation_feedback(
    const plainroot_toolkit_presentation_feedback_v1& feedback) {
  if (!prototype::large_document_profile_presentations_enabled() ||
      active_open_document_ == nullptr ||
      !active_open_document_->large_document)
    return;

  OpenDocument& opened = *active_open_document_;
  if (opened.profile_first_view_waiting_for_presentation &&
      feedback.frame_sequence >
          opened.profile_first_view_presentation_baseline &&
      feedback.outcome == PLAINROOT_TOOLKIT_PRESENTATION_PRESENTED) {
    const auto fail_first_view_profile = [&](const char* reason) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=first-view-presentation-failed reason=%s "
                   "frame_sequence=%llu\n",
                   reason,
                   static_cast<unsigned long long>(feedback.frame_sequence));
      opened.profile_first_view_waiting_for_presentation = false;
    };
    bool supported_clock = false;
#if defined(CLOCK_MONOTONIC)
    supported_clock = feedback.clock_id ==
                      static_cast<std::uint32_t>(CLOCK_MONOTONIC);
#endif
    if (!supported_clock) {
      fail_first_view_profile("clock_domain_mismatch");
    } else {
      const std::uint64_t seconds =
          (static_cast<std::uint64_t>(feedback.seconds_high) << 32) |
          feedback.seconds_low;
      constexpr std::uint64_t nanoseconds_per_second = 1'000'000'000ULL;
      if (feedback.nanoseconds >= nanoseconds_per_second ||
          seconds > (std::numeric_limits<std::uint64_t>::max() -
                     feedback.nanoseconds) /
                        nanoseconds_per_second) {
        fail_first_view_profile("invalid_timestamp");
      } else {
        const std::uint64_t presented_ns =
            seconds * nanoseconds_per_second + feedback.nanoseconds;
        if (presented_ns >= opened.profile_open_started_monotonic_ns &&
            presented_ns >=
                opened.profile_first_view_synced_monotonic_ns) {
          constexpr double nanoseconds_per_millisecond = 1'000'000.0;
          const double open_to_presented_ms = static_cast<double>(
              presented_ns - opened.profile_open_started_monotonic_ns) /
              nanoseconds_per_millisecond;
          const double sync_to_presented_ms = static_cast<double>(
              presented_ns - opened.profile_first_view_synced_monotonic_ns) /
              nanoseconds_per_millisecond;
          std::fprintf(
              stderr,
              "plainroot-editor-large-profile op=first-view-presented "
              "open_to_presented_ms=%.3f sync_to_presented_ms=%.3f "
              "presented_monotonic_ns=%llu "
              "line=%llu source_bytes=%llu frame_sequence=%llu "
              "baseline_frame_sequence=%llu clock_id=%u refresh_ns=%u\n",
              open_to_presented_ms, sync_to_presented_ms,
              static_cast<unsigned long long>(presented_ns),
              static_cast<unsigned long long>(opened.profile_first_view_line),
              static_cast<unsigned long long>(
                  opened.profile_first_view_source_size_bytes),
              static_cast<unsigned long long>(feedback.frame_sequence),
              static_cast<unsigned long long>(
                  opened.profile_first_view_presentation_baseline),
              feedback.clock_id, feedback.refresh_nanoseconds);
          opened.profile_first_view_waiting_for_presentation = false;
          if (prototype::large_document_profile_exit_after_first_view() &&
              application_ != nullptr)
            plainroot_toolkit_application_quit(application_);
        }
      }
    }
  }

  if (!opened.profile_interaction_waiting_for_presentation ||
      feedback.frame_sequence <=
          opened.profile_interaction_presentation_baseline)
    return;

  const auto fail_profile = [&](const char* reason) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=interaction-presentation-failed sample=%llu "
                 "frame_sequence=%llu reason=%s\n",
                 static_cast<unsigned long long>(
                     opened.profile_interaction_completed + 1),
                 static_cast<unsigned long long>(feedback.frame_sequence),
                 reason);
    opened.profile_interaction_waiting_for_presentation = false;
    opened.profile_interaction_action_active = false;
    opened.profile_interaction_target = 0;
    opened.profile_interaction_started_at.reset();
    opened.profile_interaction_started_monotonic_ns = 0;
    if (application_ != nullptr)
      plainroot_toolkit_application_quit(application_);
  };

  if (feedback.outcome != PLAINROOT_TOOLKIT_PRESENTATION_PRESENTED) {
    fail_profile("frame_discarded");
    return;
  }
#if defined(CLOCK_MONOTONIC)
  if (feedback.clock_id != static_cast<std::uint32_t>(CLOCK_MONOTONIC)) {
    fail_profile("clock_domain_mismatch");
    return;
  }
#else
  fail_profile("monotonic_clock_unavailable");
  return;
#endif

  const std::uint64_t seconds =
      (static_cast<std::uint64_t>(feedback.seconds_high) << 32) |
      feedback.seconds_low;
  constexpr std::uint64_t nanoseconds_per_second = 1'000'000'000ULL;
  if (feedback.nanoseconds >= nanoseconds_per_second ||
      seconds > (std::numeric_limits<std::uint64_t>::max() -
                 feedback.nanoseconds) /
                    nanoseconds_per_second) {
    fail_profile("invalid_timestamp");
    return;
  }
  const std::uint64_t presented_ns =
      seconds * nanoseconds_per_second + feedback.nanoseconds;
  if (opened.profile_interaction_started_monotonic_ns == 0 ||
      presented_ns < opened.profile_interaction_started_monotonic_ns) {
    fail_profile("presentation_before_action");
    return;
  }

  const double latency_ms = static_cast<double>(
      presented_ns - opened.profile_interaction_started_monotonic_ns) /
      1'000'000.0;
  const char* kind = opened.profile_interaction_is_navigation
                         ? "navigation"
                         : "edit";
  std::fprintf(stderr,
               "plainroot-editor-large-profile "
               "op=interaction-presented sample=%llu kind=%s "
               "latency_ms=%.3f frame_sequence=%llu "
               "baseline_frame_sequence=%llu clock_id=%u refresh_ns=%u\n",
               static_cast<unsigned long long>(
                   opened.profile_interaction_completed + 1),
               kind, latency_ms,
               static_cast<unsigned long long>(feedback.frame_sequence),
               static_cast<unsigned long long>(
                   opened.profile_interaction_presentation_baseline),
               feedback.clock_id, feedback.refresh_nanoseconds);
  try {
    auto& samples = opened.profile_interaction_is_navigation
                        ? opened.profile_interaction_navigation_presented_ms
                        : opened.profile_interaction_edit_presented_ms;
    samples.push_back(latency_ms);
  } catch (...) {
    // Keep this optional development profile best-effort under memory pressure.
  }

  opened.profile_interaction_waiting_for_presentation = false;
  opened.profile_interaction_completed++;
  opened.profile_interaction_target_line = 0;
  opened.profile_interaction_started_at.reset();
  opened.profile_interaction_started_monotonic_ns = 0;
  opened.profile_interaction_view_ready = false;
  opened.profile_interaction_operation_ready = false;
  advance_large_document_interaction_profile(
      opened, *opened.large_document);
}

}  // namespace plainroot::editor
