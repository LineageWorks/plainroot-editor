#include "editor_initial_open.hpp"

#include "editor_ui.hpp"
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
#include "editor_process_memory.hpp"
#include "large_document_profile.hpp"
#endif

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <thread>
#include <time.h>
#include <utility>

namespace plainroot::editor {
namespace {

bool environment_enabled(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0' && value[0] != '0';
}

long profile_deferred_open_delay_ms() {
  const char* value =
      std::getenv("PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN_MS");
  if (value == nullptr || value[0] == '\0') return 500;

  char* end = nullptr;
  const long delay = std::strtol(value, &end, 10);
  if (end != value && *end == '\0' && delay >= 0 && delay <= 5000)
    return delay;

  std::fprintf(stderr,
               "plainroot-editor-profile: invalid deferred-open delay; "
               "using 500 ms\n");
  return 500;
}

void log_startup_event(const char* operation, std::uint64_t monotonic_ns) {
  std::fprintf(stderr,
               "plainroot-editor-large-profile op=%s monotonic_ns=%llu\n",
               operation, static_cast<unsigned long long>(monotonic_ns));
}

std::uint64_t monotonic_now_ns() {
  timespec timestamp{};
  if (clock_gettime(CLOCK_MONOTONIC, &timestamp) != 0) return 0;
  return static_cast<std::uint64_t>(timestamp.tv_sec) * 1'000'000'000ULL +
         static_cast<std::uint64_t>(timestamp.tv_nsec);
}

std::uint64_t presentation_monotonic_ns(
    const plainroot_toolkit_presentation_feedback_v1& feedback) {
#if defined(CLOCK_MONOTONIC)
  if (feedback.clock_id != static_cast<std::uint32_t>(CLOCK_MONOTONIC))
    return 0;
#else
  return 0;
#endif

  const std::uint64_t seconds =
      (static_cast<std::uint64_t>(feedback.seconds_high) << 32) |
      feedback.seconds_low;
  constexpr std::uint64_t nanoseconds_per_second = 1'000'000'000ULL;
  if (feedback.nanoseconds >= nanoseconds_per_second ||
      seconds > (std::numeric_limits<std::uint64_t>::max() -
                 feedback.nanoseconds) /
                    nanoseconds_per_second)
    return 0;
  return seconds * nanoseconds_per_second + feedback.nanoseconds;
}

}  // namespace

struct EditorInitialOpen::State final {
  EditorUi* ui = nullptr;
  plainroot_toolkit_application* application = nullptr;
  plainroot_toolkit_window* window = nullptr;
  std::string path;
  std::thread worker;
  bool profile = false;
  bool deferred = false;
  bool open_requested = false;
  bool first_frame_recorded = false;
  std::uint64_t frame_sequence_before_open = 0;
};

EditorInitialOpen::EditorInitialOpen(
    EditorUi& ui, plainroot_toolkit_application* application, std::string path)
    : state_(std::make_unique<State>()) {
  state_->ui = &ui;
  state_->application = application;
  state_->path = std::move(path);
  state_->profile = environment_enabled(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE");
  state_->deferred = !state_->path.empty() && environment_enabled(
                                                "PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN");
}

EditorInitialOpen::~EditorInitialOpen() { join(); }

plainroot_toolkit_result_v1 EditorInitialOpen::configure(
    plainroot_toolkit_window* window) {
  State& state = *state_;
  state.window = window;
  if (state.path.empty()) return PLAINROOT_TOOLKIT_RESULT_OK;

#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (state.profile) {
    const auto result = plainroot_toolkit_window_set_presentation_callback_v1(
        window, presentation_feedback, &state);
    if (result != PLAINROOT_TOOLKIT_RESULT_OK) return result;
  }
#endif

  if (state.profile || state.deferred)
    return plainroot_toolkit_window_set_ready_callback_v1(
        window, window_ready, &state);
  return PLAINROOT_TOOLKIT_RESULT_OK;
}

void EditorInitialOpen::open_before_run() {
  if (state_->path.empty()) {
    state_->ui->open_initial_path({});
    return;
  }
  if (state_->deferred) return;
  perform_open(*state_);
}

void EditorInitialOpen::join() {
  if (state_ != nullptr && state_->worker.joinable()) state_->worker.join();
}

void EditorInitialOpen::perform_open(State& state) {
  if (state.profile) {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    if (prototype::large_document_profile_memory_baseline())
      detail::log_process_memory("empty-editor-baseline");
#endif
    state.open_requested = true;
    state.frame_sequence_before_open =
        plainroot_toolkit_window_last_frame_sequence_v1(state.window);
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=initial-open-request monotonic_ns=%llu "
                 "frame_sequence_before=%llu\n",
                 static_cast<unsigned long long>(monotonic_now_ns()),
                 static_cast<unsigned long long>(
                     state.frame_sequence_before_open));
  }
  state.ui->open_initial_path(state.path);
}

void EditorInitialOpen::open_on_application_thread(void* user_data) {
  auto* state = static_cast<State*>(user_data);
  if (state != nullptr && state->ui != nullptr) perform_open(*state);
}

void EditorInitialOpen::window_ready(void* user_data,
                                     plainroot_toolkit_window*) {
  auto* state = static_cast<State*>(user_data);
  if (state == nullptr) return;
  if (state->profile)
    log_startup_event("window-ready", monotonic_now_ns());
  if (!state->deferred || state->application == nullptr) return;

  try {
    state->worker = std::thread([state] {
      std::this_thread::sleep_for(std::chrono::milliseconds(
          profile_deferred_open_delay_ms()));
      const auto result = plainroot_toolkit_application_post_v1(
          state->application, open_on_application_thread, state, nullptr);
      if (result != PLAINROOT_TOOLKIT_RESULT_OK)
        std::fprintf(stderr,
                     "plainroot-editor-profile: unable to post deferred "
                     "open\n");
    });
  } catch (...) {
    std::fprintf(stderr,
                 "plainroot-editor-profile: unable to schedule deferred "
                 "open\n");
  }
}

void EditorInitialOpen::presentation_feedback(
    void* user_data, plainroot_toolkit_window* window,
    const plainroot_toolkit_presentation_feedback_v1* feedback) {
  auto* state = static_cast<State*>(user_data);
  if (state == nullptr || feedback == nullptr) return;
  if (state->profile && !state->first_frame_recorded &&
      feedback->outcome == PLAINROOT_TOOLKIT_PRESENTATION_PRESENTED) {
    state->first_frame_recorded = true;
    const bool open_request_precedes_frame =
        state->open_requested &&
        feedback->frame_sequence > state->frame_sequence_before_open;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=first-window-frame-presented frame_sequence=%llu "
                 "open_request_precedes_frame_submission=%u clock_id=%u "
                 "presented_monotonic_ns=%llu\n",
                 static_cast<unsigned long long>(feedback->frame_sequence),
                 open_request_precedes_frame ? 1U : 0U, feedback->clock_id,
                 static_cast<unsigned long long>(
                     presentation_monotonic_ns(*feedback)));
  }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  EditorUi::presentation_feedback_received(state->ui, window, feedback);
#endif
}

}  // namespace plainroot::editor
