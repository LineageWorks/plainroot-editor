#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/widgets.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <utility>

namespace plainroot::editor {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

void EditorUi::dispatch_large_document_completions() {
  bool perform_action_after_revert = false;
  bool discard_stale_after_revert = false;
  bool advance_queued_opens = false;
  for (const auto &opened : open_documents_) {
    auto *session = opened->large_document.get();
    if (session == nullptr) continue;
    const bool is_active = opened.get() == active_open_document_;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    if (opened->profile_index_started_at.has_value()) {
      const auto progress = session->progress();
      if (progress.index_complete || progress.failed) {
        prototype::log_large_document_profile(
            "open-to-index-complete",
            *opened->profile_index_started_at,
            progress.indexed_line_starts, progress.source_size_bytes,
            !progress.failed);
        opened->profile_index_started_at.reset();
        opened->profile_index_memory_pending = true;
        opened->profile_index_memory_failed = progress.failed;
      }
    }
    if (opened->profile_index_memory_pending &&
        try_log_large_document_memory_profile(
            opened->profile_index_memory_failed ? "index-failed"
                                                : "index-complete",
            *session))
      opened->profile_index_memory_pending = false;
#endif
    const bool was_dirty = session->dirty();
    prototype::SessionUpdate update;
    if (!session->take_update(&update)) {
      const auto progress = session->progress();
      if (is_active && !session->viewport_pending() &&
          !session->operation_pending() && !session->save_pending() &&
          !session->search_pending()) {
        for (const auto &line : session->viewport_lines()) {
          if (!line.windowed || line.byte_length != 0 ||
              progress.indexed_line_starts <= line.line_number)
            continue;
          const auto refresh = session->refresh_view();
          if (refresh == prototype::RequestStatus::queued &&
              session->viewport_pending() &&
              prototype::large_document_profile_enabled())
            std::fprintf(stderr,
                         "plainroot-editor-large-profile "
                         "op=source-bidi-boundary-refresh line=%llu "
                         "index_complete=%u indexed_line_starts=%llu "
                         "bytes_scanned=%llu queued=1\n",
                         static_cast<unsigned long long>(line.line_number),
                         progress.index_complete ? 1U : 0U,
                         static_cast<unsigned long long>(
                             progress.indexed_line_starts),
                         static_cast<unsigned long long>(progress.bytes_scanned));
          break;
        }
      }
      if (is_active && !opened->large_search_cancel_requested &&
          session->search_cancellable() && progress.search_active &&
          progress.search_bytes_total != 0) {
        const long double fraction =
            static_cast<long double>(progress.search_bytes_scanned) * 100.0L /
            static_cast<long double>(progress.search_bytes_total);
        const auto percent = static_cast<std::uint32_t>(
            std::clamp(fraction, 0.0L, 100.0L));
        if (!opened->large_search_progress_shown ||
            opened->large_search_progress_percent != percent) {
          opened->large_search_progress_percent = percent;
          opened->large_search_progress_shown = true;
          std::string status = _("Searching");
          status.append(" ");
          status.append(std::to_string(percent));
          status.append("%");
          set_status(status.c_str());
        }
      }
      update_large_document_interaction_profile(*opened, *session, nullptr);
      update_large_document_search_cancel_profile(*opened, *session, nullptr);
      update_large_document_line_window_profile(*opened, *session);
      continue;
    }

    if ((update.viewport_changed || update.viewport_failed) &&
        opened->large_document_line_seek_in_flight)
      opened->large_document_line_seek_in_flight = false;

    if (is_active && !session->search_cancellable()) {
      (void)plainroot_ui_widget_set_visible_v1(find_cancel_search_button_, 0);
      (void)plainroot_ui_widget_set_enabled_v1(find_cancel_search_button_, 0);
      opened->large_search_progress_shown = false;
      if (session->search_pending() &&
          !opened->large_search_result_loading) {
        opened->large_search_result_loading = true;
        set_status(_("Loading search result..."));
      }
    }

    if (update.viewport_changed && is_active) {
      const bool sync_viewport = !update.preserve_optimistic_edit;
      const bool profile_first_view =
          sync_viewport &&
          prototype::large_document_profile_presentations_enabled() &&
          opened->profile_open_started_monotonic_ns != 0 &&
          opened->profile_first_view_started_at.has_value() &&
          window_ != nullptr;
      const bool profile_line_window_presentation =
          sync_viewport && opened->profile_line_window_require_presentations &&
          opened->profile_line_window_action_started_monotonic_ns != 0 &&
          window_ != nullptr;
      const std::uint64_t frame_baseline =
          profile_first_view
              ? plainroot_toolkit_window_last_frame_sequence_v1(window_)
              : 0;
      const std::uint64_t line_window_frame_baseline =
          profile_line_window_presentation
              ? plainroot_toolkit_window_last_frame_sequence_v1(window_)
              : 0;
      const bool initial_view =
          sync_viewport && opened->large_document_initial_view_pending;
      if (initial_view) {
        sync_text_area();
        if (text_area_ != nullptr)
          (void)plainroot_ui_widget_accessibility_perform_action_v1(
              text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
        finish_initial_large_document_open();
        advance_queued_opens = true;
      } else if (sync_viewport) {
        sync_large_document_text_area(
            !update.viewport_matches_submitted_edit);
      }
      if (prototype::large_document_profile_enabled()) {
        const auto &viewport = session->viewport_text();
        const auto newline_count = static_cast<std::size_t>(
            std::count(viewport.begin(), viewport.end(), '\n'));
        const auto first_byte = viewport.empty()
                                    ? 0U
                                    : static_cast<unsigned char>(viewport[0]);
        std::fprintf(stderr,
                     "plainroot-editor-large-profile op=viewport-content "
                     "monotonic_ns=%llu first_line=%llu bytes=%zu "
                     "newlines=%zu "
                     "first_byte=%u\n",
                     static_cast<unsigned long long>(
                         prototype::large_document_profile_monotonic_ns()),
                     static_cast<unsigned long long>(session->first_line()),
                     viewport.size(), newline_count, first_byte);
      }
      if (!update.preserve_optimistic_edit) update_status_position();
      if (profile_first_view) {
        opened->profile_first_view_presentation_baseline = frame_baseline;
        opened->profile_first_view_synced_monotonic_ns =
            prototype::large_document_profile_monotonic_ns();
        opened->profile_first_view_source_size_bytes =
            session->progress().source_size_bytes;
        opened->profile_first_view_line = session->first_line();
        opened->profile_first_view_waiting_for_presentation = true;
      }
      if (profile_line_window_presentation &&
          !opened->profile_line_window_presentation_waiting)
        opened->profile_line_window_presentation_baseline =
            line_window_frame_baseline;
      if (opened->profile_first_view_started_at.has_value()) {
        prototype::log_large_document_profile(
            "open-to-first-viewport-sync",
            *opened->profile_first_view_started_at, session->first_line(),
            session->progress().source_size_bytes);
        opened->profile_first_view_started_at.reset();
      }
      if (opened->profile_navigation_started_at.has_value() &&
          opened->profile_navigation_target_line == session->first_line()) {
        prototype::log_large_document_profile(
            "navigation-to-viewport-sync",
            *opened->profile_navigation_started_at, session->first_line(),
            session->progress().source_size_bytes);
        opened->profile_navigation_started_at.reset();
        opened->profile_navigation_target_line = 0;
      }
      if (opened->large_replace_state == LargeReplaceState::awaiting_view)
        finish_large_document_replace(*opened,
                                      update.viewport_matches_submitted_edit);
    }
    if (update.viewport_failed && is_active) {
      if (opened->large_replace_state == LargeReplaceState::awaiting_view)
        finish_large_document_replace(*opened, false);
      if (opened->large_document_initial_view_pending) {
        sync_text_area();
        finish_initial_large_document_open();
        advance_queued_opens = true;
      } else {
        sync_large_document_text_area();
      }
      set_status(_("Unable to display the document."));
    }
    if (update.stream_finished)
      complete_large_document_clipboard(*opened, update);
    if (update.operation_finished && is_active) {
      if (!update.operation_succeeded) {
        set_status(_("The document change could not be recorded."));
        if (update.operation == prototype::CompletionKind::edit &&
            !update.preserve_optimistic_edit)
          sync_large_document_text_area();
        if (update.operation == prototype::CompletionKind::revert &&
            resume_deferred_action_after_revert_) {
          if (update.source_error == prototype::SourceError::source_changed)
            discard_stale_after_revert = true;
          else
            clear_deferred_action();
        }
      } else if (update.operation == prototype::CompletionKind::undo) {
        set_status(_("Edit undone."));
      } else if (update.operation == prototype::CompletionKind::redo) {
        set_status(_("Edit redone."));
      } else if (update.operation == prototype::CompletionKind::revert) {
        set_status(_("Changes reverted."));
        discard_active_draft();
        opened->pending_overwrite_path.clear();
        if (resume_deferred_action_after_revert_) {
          resume_deferred_action_after_revert_ = false;
          perform_action_after_revert = true;
        }
      }
      const bool ordinary_edit =
          update.operation_succeeded &&
          update.operation == prototype::CompletionKind::edit &&
          !update.replace_all_finished;
      if (!ordinary_edit || was_dirty != session->dirty()) {
        update_title();
        refresh_open_documents();
      }
      if (!ordinary_edit || !update.viewport_changed ||
          update.preserve_optimistic_edit)
        update_status_position();
      if (update.operation == prototype::CompletionKind::edit &&
          opened->profile_edit_started_at.has_value()) {
        prototype::log_large_document_profile(
            "edit-to-viewport-sync-completion",
            *opened->profile_edit_started_at, session->first_line(),
            session->progress().source_size_bytes,
            update.operation_succeeded);
        opened->profile_edit_started_at.reset();
      }
      if (opened->large_replace_state == LargeReplaceState::applying &&
          update.operation == prototype::CompletionKind::edit) {
        if (!update.operation_succeeded) {
          finish_large_document_replace(*opened, false);
        } else {
          opened->large_replace_state = LargeReplaceState::awaiting_view;
          if (update.viewport_changed)
            finish_large_document_replace(
                *opened, update.viewport_matches_submitted_edit);
        }
      }
      if (opened->large_replace_state == LargeReplaceState::replacing_all &&
          update.replace_all_finished &&
          update.operation == prototype::CompletionKind::edit) {
        restore_large_document_replace_controls(*opened);
        if (!update.operation_succeeded) {
          set_status(update.source_error == prototype::SourceError::cancelled
                         ? _("Search cancelled.")
                         : _("The replacements could not be applied."));
        } else if (update.replace_all_match_count == 0) {
          set_status(_("No match found."));
        } else {
          char message[128]{};
          std::snprintf(message, sizeof(message), _("Replaced %zu matches."),
                        static_cast<std::size_t>(
                            update.replace_all_match_count));
          set_status(message);
        }
      }
    }
    if (update.operation_finished &&
        opened->pending_large_clipboard_cut_edit &&
        update.operation == prototype::CompletionKind::edit) {
      opened->pending_large_clipboard_cut_edit = false;
      if (is_active) {
        sync_large_document_text_area(false);
        set_status(update.operation_succeeded ? _("Selection cut.")
                                               : _("Unable to cut the selection."));
      }
    }
    if (update.deferred_edit_failed && is_active) {
      sync_large_document_text_area();
      set_status(_("The latest document change could not be recorded."));
    }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    if (update.save_finished && prototype::large_document_profile_enabled()) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=save-result "
                   "result=%u committed=%u conflict=%u source_changed=%u "
                   "dirty=%u path=%s\n",
                   static_cast<unsigned>(update.save_result),
                   update.operation_succeeded ? 1U : 0U,
                   update.save_conflict ? 1U : 0U,
                   update.source_changed ? 1U : 0U,
                   session->dirty() ? 1U : 0U,
                   opened->pending_large_save_path.c_str());
    }
#endif
    const bool profile_save_dispatch =
        update.save_finished && prototype::large_document_profile_enabled();
    const auto save_dispatch_started =
        profile_save_dispatch ? std::chrono::steady_clock::now()
                              : std::chrono::steady_clock::time_point{};
    double document_model_ms = 0.0;
    double watcher_stop_ms = 0.0;
    double watcher_start_ms = 0.0;
    double text_sync_ms = 0.0;
    if (update.save_finished && update.save_conflict) {
      const std::string conflict_path =
          std::move(opened->pending_large_save_path);
      opened->pending_large_save_path.clear();
      opened->pending_overwrite_path = conflict_path;
      if (is_active) {
        update_title();
        set_status(_("File changed on disk. Press Overwrite to replace it."));
        sync_large_document_text_area();
      }
      if (resume_deferred_action_after_save_) clear_deferred_action();
    } else if (update.save_finished && update.source_changed) {
      opened->pending_large_save_path.clear();
      if (is_active) {
        (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
        set_status(_("The source file changed in place. Reopen it before saving."));
      }
      if (resume_deferred_action_after_save_) clear_deferred_action();
    } else if (update.save_finished) {
      std::string saved_path =
          std::move(opened->pending_large_save_path);
      opened->pending_large_save_path.clear();
      bool saved_path_ready = false;
      if (opened->profile_save_started_at.has_value()) {
        prototype::log_large_document_profile(
            "save-to-ui-completion", *opened->profile_save_started_at,
            session->first_line(), session->progress().source_size_bytes,
            update.operation_succeeded);
        opened->profile_save_started_at.reset();
      }
      if (update.operation_succeeded) {
        Document saved_document;
        const auto model_started =
            profile_save_dispatch ? std::chrono::steady_clock::now()
                                  : std::chrono::steady_clock::time_point{};
        const auto result = saved_document.open_loaded_utf8(saved_path, {});
        if (profile_save_dispatch)
          document_model_ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() -
                                  model_started)
                                  .count();
        if (result == PLAINROOT_CORE_FS_OK) {
          saved_path_ready = true;
          if (is_active) {
            const auto watcher_started =
                profile_save_dispatch ? std::chrono::steady_clock::now()
                                      : std::chrono::steady_clock::time_point{};
            stop_file_watch();
            if (profile_save_dispatch)
              watcher_stop_ms = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() -
                                    watcher_started)
                                    .count();
          }
          opened->document = std::move(saved_document);
          opened->external_change_detected = false;
          opened->pending_overwrite_path.clear();
          if (is_active) {
            document_ = &opened->document;
            const auto watcher_started =
                profile_save_dispatch ? std::chrono::steady_clock::now()
                                      : std::chrono::steady_clock::time_point{};
            start_file_watch(opened->document.path());
            if (profile_save_dispatch)
              watcher_start_ms = std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() -
                                     watcher_started)
                                     .count();
          }
          if (update.save_result == PLAINROOT_CORE_FS_OK) {
            if (is_active) set_status(_("File saved."));
          } else if (is_active) {
            set_status(_("File was saved, but disk durability could not be confirmed."));
          }
        } else {
          if (is_active) set_status(_("Unable to save this file."));
        }
      } else if (update.save_result ==
                 PLAINROOT_CORE_FS_COMMITTED_NOT_DURABLE) {
        if (is_active)
          set_status(_("File was saved, but disk durability could not be confirmed."));
      } else {
        if (is_active) report_file_error(update.save_result, "save", 0);
      }
      if (is_active) {
        const auto sync_started =
            profile_save_dispatch ? std::chrono::steady_clock::now()
                                  : std::chrono::steady_clock::time_point{};
        sync_text_area();
        if (profile_save_dispatch)
          text_sync_ms = std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - sync_started)
                             .count();
      }
      if (resume_deferred_action_after_save_) {
        if (update.save_result == PLAINROOT_CORE_FS_OK &&
            update.operation_succeeded && saved_path_ready && is_active)
          perform_deferred_action();
        else
          clear_deferred_action();
      }
    }
    if (profile_save_dispatch) {
      const double total_ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() -
                                  save_dispatch_started)
                                  .count();
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=save-ui-completion "
                   "total_ms=%.3f document_model_ms=%.3f "
                   "watcher_stop_ms=%.3f watcher_start_ms=%.3f "
                   "text_sync_ms=%.3f other_ms=%.3f\n",
                   total_ms, document_model_ms, watcher_stop_ms,
                   watcher_start_ms, text_sync_ms,
                   std::max(0.0, total_ms - document_model_ms -
                                       watcher_stop_ms - watcher_start_ms -
                                       text_sync_ms));
    }
    if (update.source_failed && is_active) {
      if (opened->large_replace_state != LargeReplaceState::none)
        finish_large_document_replace(*opened, false);
      (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
      if (update.source_error == prototype::SourceError::source_changed)
        set_status(_("The source file changed in place. Reopen it before saving."));
      else if (update.source_error == prototype::SourceError::result_too_large)
        report_file_error(PLAINROOT_CORE_FS_TOO_LARGE, "open", 0);
      else
        set_status(_("Unable to display the document."));
    }
    if (update.find_finished) {
      const bool cancelled =
          update.source_error == prototype::SourceError::cancelled;
      opened->large_search_progress_shown = false;
      opened->large_search_cancel_requested = false;
      opened->large_search_result_loading = false;
      if (is_active) {
        (void)plainroot_ui_widget_set_visible_v1(find_cancel_search_button_, 0);
        (void)plainroot_ui_widget_set_enabled_v1(find_cancel_search_button_, 0);
        sync_large_document_text_area(false);
        if (opened->large_replace_state == LargeReplaceState::finding) {
          if (update.find_found && !update.find_match_not_displayable &&
              update.source_error == prototype::SourceError::none) {
            const bool queued = replace_large_document_selection(
                opened->large_replace_needle, opened->large_replace_text);
            if (!queued) finish_large_document_replace(*opened, false);
          } else {
            restore_large_document_replace_controls(*opened);
            if (cancelled)
              set_status(_("Search cancelled."));
            else if (!update.find_match_not_displayable &&
                     update.source_error == prototype::SourceError::none)
              set_status(_("No match found."));
            else
              set_status(_("Unable to display the document."));
          }
        } else {
          (void)plainroot_ui_widget_set_enabled_v1(find_next_button_, 1);
          (void)plainroot_ui_widget_set_enabled_v1(replace_field_, 1);
          (void)plainroot_ui_widget_set_enabled_v1(replace_current_button_, 1);
          (void)plainroot_ui_widget_set_enabled_v1(replace_all_button_, 1);
          if (cancelled)
            set_status(_("Search cancelled."));
          else if (update.find_found)
            set_status(_("Match selected."));
          else if (!update.find_match_not_displayable &&
                   update.source_error == prototype::SourceError::none)
            set_status(_("No match found."));
          else
            set_status(_("Unable to display the document."));
        }
      }
    }
    if (is_active && opened->pending_large_document_line_seek &&
        !opened->large_document_line_seek_in_flight)
      flush_large_document_line_seek(*opened);
    update_large_document_interaction_profile(*opened, *session, &update);
    update_large_document_search_cancel_profile(*opened, *session, &update);
    update_large_document_line_window_profile(*opened, *session);
  }
  if (discard_stale_after_revert)
    discard_stale_large_document();
  else if (perform_action_after_revert)
    perform_deferred_action();
  if (advance_queued_opens) open_next_queued_path();
}

}  // namespace plainroot::editor
