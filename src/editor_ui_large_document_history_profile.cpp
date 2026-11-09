#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/ui/widgets.h>

#include <charconv>
#include <cstdio>
#include <fstream>
#include <string>
#include <system_error>

namespace plainroot::editor {
namespace {

using Phase = LargeHistoryProfilePhase;
using Clock = prototype::LargeDocumentProfileClock;

const char *phase_name(Phase phase) {
  switch (phase) {
  case Phase::edit: return "edit";
  case Phase::undo: return "undo";
  case Phase::redo: return "redo";
  }
  return "unknown";
}

prototype::CompletionKind completion_kind(Phase phase) {
  switch (phase) {
  case Phase::edit: return prototype::CompletionKind::edit;
  case Phase::undo: return prototype::CompletionKind::undo;
  case Phase::redo: return prototype::CompletionKind::redo;
  }
  return prototype::CompletionKind::edit;
}

const char *memory_stage(Phase phase) {
  switch (phase) {
  case Phase::edit: return "history-after-edits";
  case Phase::undo: return "history-after-undo";
  case Phase::redo: return "history-after-redo";
  }
  return "history-unknown";
}

bool read_kib_field(const char *path, const char *field,
                    std::uint64_t *value) {
  if (path == nullptr || field == nullptr || value == nullptr) return false;
  std::ifstream input(path);
  std::string line;
  while (std::getline(input, line)) {
    if (line.compare(0, std::char_traits<char>::length(field), field) != 0)
      continue;
    const auto begin = line.find_first_of("0123456789");
    if (begin == std::string::npos) return false;
    const auto end = line.find_first_not_of("0123456789", begin);
    const auto parsed = std::from_chars(
        line.data() + begin,
        line.data() + (end == std::string::npos ? line.size() : end), *value);
    return parsed.ec == std::errc{};
  }
  return false;
}

void report_process_memory(const char *stage) {
  std::uint64_t rss = 0;
  std::uint64_t pss = 0;
  std::uint64_t private_clean = 0;
  std::uint64_t private_dirty = 0;
  std::uint64_t peak_rss = 0;
  const bool valid =
      read_kib_field("/proc/self/smaps_rollup", "Rss:", &rss) &&
      read_kib_field("/proc/self/smaps_rollup", "Pss:", &pss) &&
      read_kib_field("/proc/self/smaps_rollup", "Private_Clean:",
                     &private_clean) &&
      read_kib_field("/proc/self/smaps_rollup", "Private_Dirty:",
                     &private_dirty) &&
      read_kib_field("/proc/self/status", "VmHWM:", &peak_rss);
  std::fprintf(stderr,
               "plainroot-editor-large-profile op=history-process-memory "
               "stage=%s rss_kib=%llu pss_kib=%llu private_kib=%llu "
               "vmhwm_kib=%llu success=%u\n",
               stage, static_cast<unsigned long long>(rss),
               static_cast<unsigned long long>(pss),
               static_cast<unsigned long long>(private_clean + private_dirty),
               static_cast<unsigned long long>(peak_rss), valid ? 1U : 0U);
}

}  // namespace

void EditorUi::advance_large_document_history_profile(
    OpenDocument &opened, prototype::LargeDocumentSession &session) {
  if (!opened.profile_history_started || opened.profile_history_finished ||
      opened.profile_history_action_active ||
      opened.profile_history_target == 0)
    return;

  opened.profile_history_view_ready = false;
  opened.profile_history_operation_ready = false;
  const auto phase = opened.profile_history_phase;
  bool queued = false;
  if (phase == LargeHistoryProfilePhase::edit) {
    (void)plainroot_ui_widget_accessibility_perform_action_v1(
        text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
    const auto edit_bytes = prototype::large_document_profile_edit_bytes();
    if (edit_bytes == 0) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=history-aborted "
                   "reason=invalid_edit_bytes\n");
      opened.profile_history_finished = true;
      plainroot_toolkit_application_quit(application_);
      return;
    }
    if (opened.profile_history_completed == 0) {
      const auto &viewport = session.viewport_text();
      const auto selection = session.selection();
      if (selection.cursor > viewport.size()) {
        std::fprintf(stderr,
                     "plainroot-editor-large-profile op=history-aborted "
                     "reason=invalid_viewport_selection\n");
        opened.profile_history_finished = true;
        plainroot_toolkit_application_quit(application_);
        return;
      }
      const auto previous_newline =
          selection.cursor == 0 ? std::string::npos
                                : viewport.rfind('\n', selection.cursor - 1);
      const auto line_begin = previous_newline == std::string::npos
                                  ? 0
                                  : previous_newline + 1;
      const auto next_newline = viewport.find('\n', selection.cursor);
      const auto line_end = next_newline == std::string::npos
                                ? viewport.size()
                                : next_newline;
      if (line_end < line_begin ||
          static_cast<std::uint64_t>(line_end - line_begin) +
                  static_cast<std::uint64_t>(edit_bytes) *
                      opened.profile_history_target >
              prototype::LargeDocumentSession::kMaximumEditableLineBytes) {
        std::fprintf(stderr,
                     "plainroot-editor-large-profile op=history-aborted "
                     "reason=edit_payload_exceeds_line_limit "
                     "existing_bytes=%zu requested_bytes=%llu "
                     "maximum_bytes=%zu\n",
                     line_end - line_begin,
                     static_cast<unsigned long long>(
                         static_cast<std::uint64_t>(edit_bytes) *
                         opened.profile_history_target),
                     prototype::LargeDocumentSession::kMaximumEditableLineBytes);
        opened.profile_history_finished = true;
        plainroot_toolkit_application_quit(application_);
        return;
      }
    }
    try {
      opened.profile_interaction_insert_text.assign(edit_bytes, 'x');
    } catch (...) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=history-aborted "
                   "reason=edit_payload_allocation_failed\n");
      opened.profile_history_finished = true;
      plainroot_toolkit_application_quit(application_);
      return;
    }
    queued = plainroot_ui_context_insert_text_v1(
                 context_, opened.profile_interaction_insert_text.data(),
                 static_cast<std::uint32_t>(
                     opened.profile_interaction_insert_text.size())) ==
             PLAINROOT_UI_RESULT_OK;
  } else {
    const auto status = phase == LargeHistoryProfilePhase::undo
                            ? session.undo()
                            : session.redo();
    queued = status == prototype::RequestStatus::queued;
  }

  if (!queued || !session.operation_pending()) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=history-aborted "
                 "phase=%s completed=%u reason=request_rejected\n",
                 phase_name(phase), opened.profile_history_completed);
    opened.profile_history_finished = true;
    plainroot_toolkit_application_quit(application_);
    return;
  }
  opened.profile_history_action_active = true;
}

void EditorUi::update_large_document_history_profile(
    OpenDocument &opened, prototype::LargeDocumentSession &session,
    const prototype::SessionUpdate *update) {
  if (opened.profile_history_finished) return;

  if (!opened.profile_history_started) {
    const auto progress = session.progress();
    if (progress.failed) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=history-aborted "
                   "reason=document_index_failed\n");
      opened.profile_history_finished = true;
      plainroot_toolkit_application_quit(application_);
      return;
    }
    if (!progress.index_complete || !session.viewport_ready()) return;

    opened.profile_history_started = true;
    opened.profile_history_phase = LargeHistoryProfilePhase::edit;
    opened.profile_history_phase_started_at = Clock::now();
    prototype::log_large_document_memory_profile(
        "history-before-edits", session.memory_profile());
    report_process_memory("history-before-edits");
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=history-phase "
                 "stage=before-edits requested=%u source_bytes=%llu\n",
                 opened.profile_history_target,
                 static_cast<unsigned long long>(progress.source_size_bytes));
  }

  if (update != nullptr) {
    const auto phase = opened.profile_history_phase;
    if (update->source_failed || update->viewport_failed ||
        (update->operation_finished &&
         update->operation == completion_kind(phase) &&
         !update->operation_succeeded)) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=history-aborted "
                   "phase=%s completed=%u reason=operation_failed\n",
                   phase_name(phase), opened.profile_history_completed);
      opened.profile_history_finished = true;
      plainroot_toolkit_application_quit(application_);
      return;
    }
    if (!opened.profile_history_action_active) return;
    if (update->viewport_changed) opened.profile_history_view_ready = true;
    if (update->operation_finished &&
        update->operation == completion_kind(phase) &&
        update->operation_succeeded)
      opened.profile_history_operation_ready = true;
  }

  if (!opened.profile_history_action_active) {
    if (!opened.profile_history_started) return;
    if (!opened.profile_history_phase_started_at)
      opened.profile_history_phase_started_at = Clock::now();
    advance_large_document_history_profile(opened, session);
    return;
  }

  if (!opened.profile_history_view_ready ||
      !opened.profile_history_operation_ready)
    return;

  opened.profile_history_action_active = false;
  ++opened.profile_history_completed;
  if (opened.profile_history_completed < opened.profile_history_target) {
    advance_large_document_history_profile(opened, session);
    return;
  }

  const auto phase = opened.profile_history_phase;
  const double elapsed_ms = opened.profile_history_phase_started_at
      ? std::chrono::duration<double, std::milli>(
            Clock::now() - *opened.profile_history_phase_started_at)
            .count()
      : 0.0;
  prototype::log_large_document_memory_profile(memory_stage(phase),
                                               session.memory_profile());
  report_process_memory(memory_stage(phase));
  std::fprintf(stderr,
               "plainroot-editor-large-profile op=history-phase "
               "stage=%s operations=%u elapsed_ms=%.3f source_bytes=%llu\n",
               phase_name(phase), opened.profile_history_completed, elapsed_ms,
               static_cast<unsigned long long>(
                   session.progress().source_size_bytes));

  opened.profile_history_completed = 0;
  opened.profile_history_view_ready = false;
  opened.profile_history_operation_ready = false;
  opened.profile_history_phase_started_at = Clock::now();
  if (phase == LargeHistoryProfilePhase::edit) {
    opened.profile_history_phase = LargeHistoryProfilePhase::undo;
  } else if (phase == LargeHistoryProfilePhase::undo) {
    opened.profile_history_phase = LargeHistoryProfilePhase::redo;
  } else {
    opened.profile_history_finished = true;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=history-profile-complete "
                 "edits=%u\n",
                 opened.profile_history_target);
    return;
  }
  advance_large_document_history_profile(opened, session);
}

}  // namespace plainroot::editor
