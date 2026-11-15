#include "editor_ui.hpp"
#include "editor_ui_large_document_save_profile.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

namespace plainroot::editor {

struct LargeDocumentSaveProbeState {
  plainroot_toolkit_application* application = nullptr;
  std::chrono::milliseconds interval{10};
  std::atomic_bool stopping = false;
  std::atomic_bool sample_pending = false;
  std::atomic_bool failed = false;
  std::mutex wait_mutex;
  std::condition_variable wait_condition;
  mutable std::mutex samples_mutex;
  std::vector<double> samples_ms;
  std::chrono::steady_clock::time_point posted_at{};
  std::chrono::steady_clock::time_point callback_at{};
  bool posted_at_ready = false;
  bool callback_at_ready = false;
};

namespace {

using Clock = std::chrono::steady_clock;

struct HeartbeatTask {
  std::shared_ptr<LargeDocumentSaveProbeState> state;
  bool completed = false;
};

struct ReportTask {
  std::shared_ptr<LargeDocumentSaveProbeState> state;
  LargeDocumentSaveResponsivenessProbe::CompletionFn completion = nullptr;
  void* user_data = nullptr;
};

void finalize_heartbeat_locked(LargeDocumentSaveProbeState& state) {
  if (!state.posted_at_ready || !state.callback_at_ready) return;

  const double elapsed_ms = std::max(
      0.0, std::chrono::duration<double, std::milli>(
               state.callback_at - state.posted_at)
               .count());
  try {
    state.samples_ms.push_back(elapsed_ms);
  } catch (...) {
    state.failed.store(true);
  }
  state.posted_at_ready = false;
  state.callback_at_ready = false;
  state.sample_pending.store(false);
}

void record_heartbeat(void* user_data) {
  auto* task = static_cast<HeartbeatTask*>(user_data);
  task->completed = true;
  const auto callback_at = Clock::now();
  {
    std::lock_guard lock(task->state->samples_mutex);
    task->state->callback_at = callback_at;
    task->state->callback_at_ready = true;
    finalize_heartbeat_locked(*task->state);
  }
}

void destroy_heartbeat(void* user_data) {
  auto* task = static_cast<HeartbeatTask*>(user_data);
  if (!task->completed) {
    {
      std::lock_guard lock(task->state->samples_mutex);
      task->state->posted_at_ready = false;
      task->state->callback_at_ready = false;
      task->state->sample_pending.store(false);
    }
    task->state->failed.store(true);
  }
  delete task;
}

void record_heartbeat_posted(
    const std::shared_ptr<LargeDocumentSaveProbeState>& state) {
  const auto posted_at = Clock::now();
  std::lock_guard lock(state->samples_mutex);
  state->posted_at = posted_at;
  state->posted_at_ready = true;
  finalize_heartbeat_locked(*state);
}

LargeDocumentSaveResponsivenessProbe::Stats summarize(
    const LargeDocumentSaveProbeState& state) {
  LargeDocumentSaveResponsivenessProbe::Stats stats{};
  std::vector<double> samples;
  try {
    std::lock_guard lock(state.samples_mutex);
    samples = state.samples_ms;
  } catch (...) {
    stats.failed = true;
    return stats;
  }
  stats.samples = samples.size();
  stats.pending_samples = state.sample_pending.load() ? 1U : 0U;
  stats.failed = state.failed.load();
  if (samples.empty()) return stats;

  std::sort(samples.begin(), samples.end());
  const auto percentile = [&samples](double fraction) {
    const auto rank = static_cast<std::size_t>(
        std::ceil(fraction * static_cast<double>(samples.size())));
    return samples[std::max<std::size_t>(1, rank) - 1];
  };
  stats.p50_ms = percentile(0.50);
  stats.p95_ms = percentile(0.95);
  stats.p99_ms = percentile(0.99);
  stats.max_ms = samples.back();
  stats.sample_delays_ms = std::move(samples);
  return stats;
}

void finish_report(void* user_data) {
  auto* task = static_cast<ReportTask*>(user_data);
  const auto stats = summarize(*task->state);
  if (task->completion != nullptr) {
    try {
      task->completion(task->user_data, stats);
    } catch (...) {
    }
  }
}

void destroy_report(void* user_data) {
  delete static_cast<ReportTask*>(user_data);
}

}  // namespace

LargeDocumentSaveResponsivenessProbe::~LargeDocumentSaveResponsivenessProbe() {
  stop();
}

bool LargeDocumentSaveResponsivenessProbe::start(
    plainroot_toolkit_application* application,
    std::chrono::milliseconds interval) {
  if (application == nullptr || interval.count() <= 0 ||
      state_ != nullptr || worker_.joinable())
    return false;

  std::shared_ptr<LargeDocumentSaveProbeState> state;
  try {
    state = std::make_shared<LargeDocumentSaveProbeState>();
  } catch (...) {
    return false;
  }
  state->application = application;
  state->interval = interval;
  try {
    worker_ = std::thread([state] {
      std::unique_lock wait_lock(state->wait_mutex);
      while (!state->stopping.load()) {
        const bool stopped = state->wait_condition.wait_for(
            wait_lock, state->interval,
            [&] { return state->stopping.load(); });
        if (stopped)
          break;
        wait_lock.unlock();

        bool expected = false;
        if (!state->sample_pending.compare_exchange_strong(expected, true)) {
          wait_lock.lock();
          continue;
        }
        auto* task = new (std::nothrow) HeartbeatTask{state};
        if (task == nullptr) {
          state->sample_pending.store(false);
          state->failed.store(true);
          break;
        }
        const auto result = plainroot_toolkit_application_post_v1(
            state->application, record_heartbeat, task, destroy_heartbeat);
        if (result != PLAINROOT_TOOLKIT_RESULT_OK) {
          delete task;
          state->sample_pending.store(false);
          state->failed.store(true);
          break;
        }
        // Start the dispatch-latency interval after the toolkit accepted the
        // task. Keep this timestamp handshake safe if the owner thread runs
        // and destroys the callback before post_v1 returns.
        record_heartbeat_posted(state);
        wait_lock.lock();
      }
    });
  } catch (...) {
    return false;
  }
  state_ = std::move(state);
  return true;
}

bool LargeDocumentSaveResponsivenessProbe::stop_and_report(
    CompletionFn completion, void* user_data) {
  if (state_ == nullptr || completion == nullptr) return false;
  stop();

  auto* task = new (std::nothrow) ReportTask{state_, completion, user_data};
  if (task == nullptr) return false;
  const auto result = plainroot_toolkit_application_post_v1(
      state_->application, finish_report, task, destroy_report);
  if (result != PLAINROOT_TOOLKIT_RESULT_OK) {
    delete task;
    return false;
  }
  return true;
}

void LargeDocumentSaveResponsivenessProbe::stop() noexcept {
  if (state_ != nullptr) {
    state_->stopping.store(true);
    state_->wait_condition.notify_all();
  }
  if (worker_.joinable()) worker_.join();
}

void EditorUi::complete_large_document_save_profile(
    const LargeDocumentSaveResponsivenessProbe::Stats& stats) {
  auto* opened = active_open_document_;
  const bool profile_waiting =
      opened != nullptr &&
      opened->profile_line_window_phase ==
          LargeLineWindowProfilePhase::waiting_for_save_probe_report;
  const bool passed = profile_waiting && !stats.failed &&
                      stats.pending_samples == 0 && stats.samples >= 2;
  const bool target_passed = stats.p95_ms <= 16.7 && stats.p99_ms <= 33.4;
  // This record is emitted in pieces while the renderer worker can also log.
  // Hold stderr's stream lock so another thread cannot split the profile row.
  flockfile(stderr);
  std::fprintf(stderr,
               "plainroot-editor-large-profile "
               "op=save-event-loop-responsiveness samples=%zu pending=%zu "
               "p50_ms=%.3f p95_ms=%.3f p99_ms=%.3f max_ms=%.3f "
               "target_p95_ms=16.7 target_p99_ms=33.4 target_pass=%u "
               "samples_ms=",
               stats.samples, stats.pending_samples, stats.p50_ms,
               stats.p95_ms, stats.p99_ms, stats.max_ms,
               target_passed ? 1U : 0U);
  for (std::size_t i = 0; i < stats.sample_delays_ms.size(); ++i)
    std::fprintf(stderr, "%s%.3f", i == 0 ? "" : ",",
                 stats.sample_delays_ms[i]);
  std::fprintf(stderr, " success=%u\n", passed ? 1U : 0U);
  funlockfile(stderr);

  if (!passed) {
    if (opened != nullptr)
      opened->profile_line_window_phase = LargeLineWindowProfilePhase::failed;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile success=0 "
                 "reason=save_event_loop_responsiveness\n");
    plainroot_toolkit_application_quit(application_);
    return;
  }

  if (opened->profile_line_window_wait_for_index ||
      opened->profile_line_window_seek_enabled) {
    opened->profile_line_window_phase =
        LargeLineWindowProfilePhase::waiting_for_index_completion;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-key-profile wait=index-after-edit "
                 "started=1 slider_seek=%u\n",
                 opened->profile_line_window_seek_enabled ? 1U : 0U);
    if (opened->large_document != nullptr)
      update_large_document_line_window_profile(*opened,
                                                *opened->large_document);
    return;
  }

  opened->profile_line_window_phase = LargeLineWindowProfilePhase::complete;
  opened->profile_line_window_started_at.reset();
  std::fprintf(stderr,
               "plainroot-editor-large-profile "
               "op=line-window-key-profile success=1 "
               "edit=1 undo=1 redo=1 save=1 conflict=1 overwrite=1 "
               "enter_guard=1 shift_enter_guard=1 save_responsiveness=1 "
               "insert_at=%llu\n",
               static_cast<unsigned long long>(
                   opened->profile_line_window_expected_insert_offset));
  plainroot_toolkit_application_quit(application_);
}

}  // namespace plainroot::editor
