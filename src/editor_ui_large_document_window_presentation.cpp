#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <cstdio>
#include <limits>

namespace plainroot::editor {

bool EditorUi::begin_large_document_line_window_presentation(
    OpenDocument& opened, const char* step) {
  if (!opened.profile_line_window_require_presentations)
    return false;

  if (opened.profile_line_window_presentation_complete) {
    opened.profile_line_window_presentation_complete = false;
    opened.profile_line_window_action_started_monotonic_ns = 0;
    opened.profile_line_window_presentation_step.clear();
    return false;
  }
  if (opened.profile_line_window_presentation_waiting)
    return true;

  plainroot_toolkit_window_state_v1 state{};
  state.struct_size = sizeof(state);
  if (window_ == nullptr ||
      plainroot_toolkit_window_get_state(window_, &state) !=
          PLAINROOT_TOOLKIT_RESULT_OK ||
      (state.flags &
       PLAINROOT_TOOLKIT_WINDOW_PRESENTATION_FEEDBACK_AVAILABLE) == 0) {
    opened.profile_line_window_phase = LargeLineWindowProfilePhase::failed;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile success=0 "
                 "reason=presentation_feedback_unavailable step=%s\n",
                 step);
    if (application_ != nullptr)
      plainroot_toolkit_application_quit(application_);
    return true;
  }

  if (opened.profile_line_window_action_started_monotonic_ns == 0) {
    opened.profile_line_window_phase = LargeLineWindowProfilePhase::failed;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile success=0 "
                 "reason=invalid_action_timestamp step=%s\n",
                 step);
    if (application_ != nullptr)
      plainroot_toolkit_application_quit(application_);
    return true;
  }

  try {
    opened.profile_line_window_presentation_step = step;
  } catch (...) {
    opened.profile_line_window_phase = LargeLineWindowProfilePhase::failed;
    std::fprintf(stderr, "plainroot-editor-large-profile "
                         "op=line-window-key-profile success=0 "
                         "reason=presentation_profile_allocation_failed\n");
    if (application_ != nullptr)
      plainroot_toolkit_application_quit(application_);
    return true;
  }

  opened.profile_line_window_presentation_waiting = true;
  std::fprintf(stderr,
               "plainroot-editor-large-profile "
               "op=line-window-presentation-wait step=%s "
               "baseline_frame_sequence=%llu action_started_ns=%llu\n",
               step,
               static_cast<unsigned long long>(
                   opened.profile_line_window_presentation_baseline),
               static_cast<unsigned long long>(
                   opened.profile_line_window_action_started_monotonic_ns));
  return true;
}

bool EditorUi::handle_large_document_line_window_presentation_feedback(
    const plainroot_toolkit_presentation_feedback_v1 &feedback) {
  OpenDocument *opened = active_open_document_;
  if (opened == nullptr) return false;

  const bool source_bidi_presentation_candidate =
      opened->profile_line_window_require_presentations &&
      opened->profile_line_window_require_source_bidi &&
      opened->profile_line_window_source_bidi_summary_installed &&
      !opened->profile_line_window_source_bidi_presented &&
      feedback.frame_sequence >
          opened->profile_line_window_source_bidi_frame_baseline &&
      feedback.outcome == PLAINROOT_TOOLKIT_PRESENTATION_PRESENTED;
  bool source_bidi_presentation_recorded = false;
  if (source_bidi_presentation_candidate) {
#if defined(CLOCK_MONOTONIC)
    if (feedback.clock_id != static_cast<std::uint32_t>(CLOCK_MONOTONIC)) {
      opened->profile_line_window_phase = LargeLineWindowProfilePhase::failed;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile success=0 "
                   "reason=source_bidi_clock_domain_mismatch\n");
      if (application_ != nullptr)
        plainroot_toolkit_application_quit(application_);
      return true;
    }
#else
    opened->profile_line_window_phase = LargeLineWindowProfilePhase::failed;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile success=0 "
                 "reason=source_bidi_monotonic_clock_unavailable\n");
    if (application_ != nullptr)
      plainroot_toolkit_application_quit(application_);
    return true;
#endif

    const std::uint64_t seconds =
        (static_cast<std::uint64_t>(feedback.seconds_high) << 32) |
        feedback.seconds_low;
    constexpr std::uint64_t nanoseconds_per_second = 1'000'000'000ULL;
    if (feedback.nanoseconds >= nanoseconds_per_second ||
        seconds >
            (std::numeric_limits<std::uint64_t>::max() -
             feedback.nanoseconds) /
                nanoseconds_per_second) {
      opened->profile_line_window_phase = LargeLineWindowProfilePhase::failed;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile success=0 "
                   "reason=source_bidi_presentation_timestamp_invalid\n");
      if (application_ != nullptr)
        plainroot_toolkit_application_quit(application_);
      return true;
    }
    const std::uint64_t presented_ns =
        seconds * nanoseconds_per_second + feedback.nanoseconds;
    const std::uint64_t sync_ns =
        opened->profile_line_window_source_bidi_sync_monotonic_ns;
    if (sync_ns == 0 || presented_ns < sync_ns) {
      opened->profile_line_window_phase = LargeLineWindowProfilePhase::failed;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-key-profile success=0 "
                   "reason=source_bidi_presentation_precedes_sync "
                   "sync_ns=%llu presented_ns=%llu frame_sequence=%llu\n",
                   static_cast<unsigned long long>(sync_ns),
                   static_cast<unsigned long long>(presented_ns),
                   static_cast<unsigned long long>(feedback.frame_sequence));
      if (application_ != nullptr)
        plainroot_toolkit_application_quit(application_);
      return true;
    }

    const double latency_ms =
        static_cast<double>(presented_ns - sync_ns) / 1'000'000.0;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-presented step=source-bidi-refined "
                 "latency_ms=%.3f presented_monotonic_ns=%llu "
                 "frame_sequence=%llu baseline_frame_sequence=%llu "
                 "clock_id=%u refresh_ns=%u input=source-bidi-ui-sync\n",
                 latency_ms, static_cast<unsigned long long>(presented_ns),
                 static_cast<unsigned long long>(feedback.frame_sequence),
                 static_cast<unsigned long long>(
                     opened->profile_line_window_source_bidi_frame_baseline),
                 feedback.clock_id, feedback.refresh_nanoseconds);
    opened->profile_line_window_source_bidi_presented = true;
    source_bidi_presentation_recorded = true;
  }

  if (opened->profile_line_window_phase ==
      LargeLineWindowProfilePhase::waiting_for_seek_baseline) {
    // The baseline may still be pending when this phase starts. Its successful
    // presentation is sufficient; requiring a later frame can deadlock an idle
    // profile before it dispatches the interaction that would dirty the window.
    if (feedback.frame_sequence <
            opened->profile_line_window_presentation_baseline ||
        feedback.outcome != PLAINROOT_TOOLKIT_PRESENTATION_PRESENTED)
      return true;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-seek-baseline-presented "
                 "frame_sequence=%llu\n",
                 static_cast<unsigned long long>(feedback.frame_sequence));
    opened->profile_line_window_phase =
        LargeLineWindowProfilePhase::ready_for_line_seek;
    if (opened->large_document != nullptr)
      update_large_document_line_seek_profile(*opened,
                                               *opened->large_document);
    return true;
  }

  if (!opened->profile_line_window_presentation_waiting) {
    if (source_bidi_presentation_recorded &&
        opened->large_document != nullptr)
      update_large_document_line_window_profile(*opened,
                                                *opened->large_document);
    return source_bidi_presentation_recorded;
  }

  if (feedback.frame_sequence <=
          opened->profile_line_window_presentation_baseline) {
    if (source_bidi_presentation_recorded &&
        opened->large_document != nullptr)
      update_large_document_line_window_profile(*opened,
                                                *opened->large_document);
    return true;
  }

  if (feedback.outcome != PLAINROOT_TOOLKIT_PRESENTATION_PRESENTED) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-frame-discarded step=%s "
                 "frame_sequence=%llu\n",
                 opened->profile_line_window_presentation_step.c_str(),
                 static_cast<unsigned long long>(feedback.frame_sequence));
    return true;
  }

  const auto fail = [this, opened](const char* reason) {
    opened->profile_line_window_presentation_waiting = false;
    opened->profile_line_window_phase = LargeLineWindowProfilePhase::failed;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-presentation-failed step=%s reason=%s\n",
                 opened->profile_line_window_presentation_step.c_str(), reason);
    if (application_ != nullptr)
      plainroot_toolkit_application_quit(application_);
  };

#if defined(CLOCK_MONOTONIC)
  if (feedback.clock_id != static_cast<std::uint32_t>(CLOCK_MONOTONIC)) {
    fail("clock_domain_mismatch");
    return true;
  }
#else
  fail("monotonic_clock_unavailable");
  return true;
#endif

  const std::uint64_t seconds =
      (static_cast<std::uint64_t>(feedback.seconds_high) << 32) |
      feedback.seconds_low;
  constexpr std::uint64_t nanoseconds_per_second = 1'000'000'000ULL;
  if (feedback.nanoseconds >= nanoseconds_per_second ||
      seconds >
          (std::numeric_limits<std::uint64_t>::max() - feedback.nanoseconds) /
              nanoseconds_per_second) {
    fail("invalid_timestamp");
    return true;
  }

  const std::uint64_t presented_ns =
      seconds * nanoseconds_per_second + feedback.nanoseconds;
  if (opened->profile_line_window_action_started_monotonic_ns == 0 ||
      presented_ns < opened->profile_line_window_action_started_monotonic_ns) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-presentation-timestamp-mismatch "
                 "step=%s presented_ns=%llu action_started_ns=%llu "
                 "frame_sequence=%llu baseline_frame_sequence=%llu "
                 "clock_id=%u\n",
                 opened->profile_line_window_presentation_step.c_str(),
                 static_cast<unsigned long long>(presented_ns),
                 static_cast<unsigned long long>(
                     opened->profile_line_window_action_started_monotonic_ns),
                 static_cast<unsigned long long>(feedback.frame_sequence),
                 static_cast<unsigned long long>(
                     opened->profile_line_window_presentation_baseline),
                 feedback.clock_id);
    fail("presentation_before_action");
    return true;
  }

  const double latency_ms =
      static_cast<double>(
          presented_ns -
          opened->profile_line_window_action_started_monotonic_ns) /
      1'000'000.0;
  const char* input_kind =
      opened->profile_line_window_compositor_key_input &&
              opened->profile_line_window_presentation_step == "next-window"
          ? "compositor-routed-key"
          : opened->profile_line_window_presentation_step == "source-bidi-refined"
          || opened->profile_line_window_presentation_step ==
                 "post-edit-source-bidi-refined"
          ? "source-bidi-ui-sync"
          : opened->profile_line_window_presentation_step == "slider-seek"
              ? (prototype::
                         large_document_profile_line_windows_seek_compositor_input()
                     ? "compositor-virtual-pointer"
                     : prototype::
                               large_document_profile_line_windows_seek_pointer_input()
                           ? "synthetic-slider-pointer"
                           : "synthetic-slider-key")
              : (opened->profile_line_window_presentation_step ==
                         "pointer-caret" ||
                 opened->profile_line_window_presentation_step ==
                         "pointer-drag")
                    ? (prototype::
                               large_document_profile_line_windows_compositor_pointer_input()
                           ? "compositor-virtual-pointer"
                           : "synthetic-text-area-pointer")
                    : "synthetic-ui-key";
  std::fprintf(stderr,
               "plainroot-editor-large-profile "
               "op=line-window-presented step=%s "
               "latency_ms=%.3f presented_monotonic_ns=%llu "
               "frame_sequence=%llu baseline_frame_sequence=%llu "
               "clock_id=%u refresh_ns=%u input=%s\n",
               opened->profile_line_window_presentation_step.c_str(),
               latency_ms, static_cast<unsigned long long>(presented_ns),
               static_cast<unsigned long long>(feedback.frame_sequence),
               static_cast<unsigned long long>(
                   opened->profile_line_window_presentation_baseline),
               feedback.clock_id, feedback.refresh_nanoseconds, input_kind);
  opened->profile_line_window_presentation_waiting = false;
  if (opened->profile_line_window_presentation_step == "enter-provisional") {
    opened->profile_line_window_provisional_presented = true;
    opened->profile_line_window_presentation_complete = false;
  } else {
    opened->profile_line_window_presentation_complete = true;
  }
  if (opened->large_document != nullptr)
    update_large_document_line_window_profile(*opened, *opened->large_document);
  return true;
}

}  // namespace plainroot::editor
