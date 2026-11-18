#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/widgets.h>

#include <cstdio>
#include <utility>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

} // namespace

bool EditorUi::start_large_document(std::string path, bool replace_active) {
  if (!prototype::large_document_path_enabled())
    return false;

  const bool defer_initial_view =
      active_open_document_ == nullptr && !restoring_session_;
  Document loaded_document;
  std::int32_t native_error = 0;
  const auto document_result =
      loaded_document.open_loaded_utf8(path, {}, &native_error);
  if (document_result != PLAINROOT_CORE_FS_OK) {
    report_file_error(document_result, "open", native_error);
    return true;
  }

  std::unique_ptr<prototype::LargeDocumentSession> session;
  try {
    session = std::make_unique<prototype::LargeDocumentSession>(
        path, filesystem_wakeup, this,
        prototype::LargeDocumentSource::kDefaultBidiVisualIndexLimitBytes,
        large_document_shaping_context_, large_document_shaping_language_,
        prototype::large_document_open_limit_override_enabled()
            ? 0
            : Document::kMaximumFileBytes);
  } catch (...) {
    set_status(_("Unable to display the document."));
    return true;
  }
  if (!session->start()) {
    set_status(_("Unable to display the document."));
    return true;
  }

  OpenDocument *destination = nullptr;
  try {
    if (replace_active && active_open_document_ != nullptr) {
      destination = active_open_document_;
      discard_active_draft();
      destination->document = std::move(loaded_document);
      destination->large_document = std::move(session);
    } else {
      auto opened = std::make_unique<OpenDocument>();
      opened->id = next_open_document_id_++;
      opened->document = std::move(loaded_document);
      opened->large_document = std::move(session);
      destination = opened.get();
      open_documents_.push_back(std::move(opened));
    }
  } catch (...) {
    set_status(_("Unable to open another document."));
    return true;
  }

  destination->pending_overwrite_path.clear();
  destination->pending_large_save_path.clear();
  destination->large_document_initial_view_pending = defer_initial_view;
  destination->profile_first_view_started_at =
      profile_pending_large_open_started_at_;
  destination->profile_open_started_monotonic_ns =
      profile_pending_large_open_started_monotonic_ns_;
  destination->profile_first_view_presentation_baseline = 0;
  destination->profile_first_view_synced_monotonic_ns = 0;
  destination->profile_first_view_source_size_bytes = 0;
  destination->profile_first_view_line = 0;
  destination->profile_first_view_waiting_for_presentation = false;
  destination->profile_index_started_at =
      std::move(profile_pending_large_open_started_at_);
  destination->profile_index_memory_pending = false;
  destination->profile_index_memory_failed = false;
  destination->profile_navigation_started_at.reset();
  destination->profile_navigation_target_line = 0;
  destination->profile_edit_started_at.reset();
  destination->profile_save_started_at.reset();
  destination->profile_line_window_enabled =
      prototype::large_document_profile_line_windows();
  destination->profile_line_window_seek_enabled =
      prototype::large_document_profile_line_windows_seek();
  destination->profile_line_window_phase =
      LargeLineWindowProfilePhase::waiting_for_placeholder;
  destination->profile_line_window_row_start = 0;
  destination->profile_line_window_expected_cursor = 0;
  destination->profile_line_window_next_window_document_offset = 0;
  destination->profile_line_window_expected_insert_offset = 0;
  destination->profile_line_window_index_complete_at_first_request = false;
  destination->profile_line_window_require_source_bidi =
      prototype::large_document_profile_line_windows_require_source_bidi();
  destination->profile_line_window_source_bidi_during_index =
      prototype::large_document_profile_line_windows_source_bidi_during_index();
  destination->profile_line_window_wait_for_post_edit_source_bidi =
      prototype::large_document_profile_line_windows_post_edit_source_bidi();
  destination->profile_line_window_wait_for_index =
      prototype::large_document_profile_line_windows_wait_for_index();
  destination->profile_line_window_require_presentations =
      prototype::large_document_profile_line_windows_presentations();
  destination->profile_line_window_compositor_key_input =
      prototype::large_document_profile_line_windows_compositor_key_input();
  destination->profile_line_window_presentation_waiting = false;
  destination->profile_line_window_presentation_complete = false;
  destination->profile_line_window_provisional_presented = false;
  destination->profile_line_window_presentation_baseline = 0;
  destination->profile_line_window_action_started_monotonic_ns = 0;
  destination->profile_line_window_compositor_key = 0;
  destination->profile_line_window_source_bidi_summary_installed = false;
  destination->profile_line_window_source_bidi_presented = false;
  destination->profile_line_window_source_bidi_sync_monotonic_ns = 0;
  destination->profile_line_window_source_bidi_frame_baseline = 0;
  destination->profile_line_window_post_edit_source_bidi_started_at.reset();
  destination->profile_line_window_pointer_caret_dispatched = false;
  destination->profile_line_window_pointer_caret_external_ready_reported =
      false;
  destination->profile_line_window_pointer_caret_external_down = false;
  destination->profile_line_window_pointer_drag_dispatched = false;
  destination->profile_line_window_pointer_drag_external_ready_reported =
      false;
  destination->profile_line_window_pointer_drag_external_down = false;
  destination->profile_line_window_pointer_drag_anchor_captured = false;
  destination->profile_line_window_pointer_previous_local_cursor = 0;
  destination->profile_line_window_pointer_drag_line = 0;
  destination->profile_line_window_pointer_drag_document_base = 0;
  destination->profile_line_window_pointer_drag_anchor = 0;
  destination->profile_line_window_pointer_drag_previous_window_end = 0;
  destination->profile_line_window_original_view.clear();
  destination->profile_line_window_expected_view.clear();
  destination->profile_line_window_save_as_path.clear();
  destination->profile_line_window_presentation_step.clear();
  destination->profile_line_window_started_at =
      destination->profile_line_window_enabled
          ? std::optional<prototype::LargeDocumentProfileClock::time_point>(
                prototype::LargeDocumentProfileClock::now())
          : std::nullopt;
  destination->profile_line_window_action_started_at.reset();
  if (destination->profile_line_window_enabled)
    std::fprintf(stderr, "plainroot-editor-large-profile "
                         "op=line-window-key-profile start=1\n");
  destination->profile_history_target =
      destination->profile_line_window_enabled
          ? 0
          : prototype::large_document_profile_history_edit_count();
  destination->profile_search_cancel_target =
      !destination->profile_line_window_enabled &&
              destination->profile_history_target == 0 &&
              !prototype::large_document_profile_pending_view_edit() &&
              prototype::large_document_profile_interaction_count() == 0
          ? prototype::large_document_profile_search_cancel_count()
          : 0;
  destination->profile_search_cancel_completed = 0;
  destination->profile_search_cancel_started = false;
  destination->profile_search_cancel_dialog_open = false;
  destination->profile_search_cancel_in_flight = false;
  destination->profile_search_cancel_requested = false;
  destination->profile_search_cancel_waiting_for_presentation = false;
  destination->profile_search_cancel_requested_at.reset();
  destination->profile_search_cancel_request_monotonic_ns = 0;
  destination->profile_search_cancel_ui_completion_monotonic_ns = 0;
  destination->profile_search_cancel_presentation_baseline = 0;
  destination->profile_search_cancel_ui_ms.clear();
  destination->profile_search_cancel_presented_ms.clear();
  destination->profile_search_cancel_completion_to_presented_ms.clear();
  if (destination->profile_search_cancel_target != 0) {
    try {
      destination->profile_search_cancel_ui_ms.reserve(
          destination->profile_search_cancel_target);
      destination->profile_search_cancel_presented_ms.reserve(
          destination->profile_search_cancel_target);
      destination->profile_search_cancel_completion_to_presented_ms.reserve(
          destination->profile_search_cancel_target);
    } catch (...) {
      destination->profile_search_cancel_target = 0;
    }
  }
  destination->profile_interaction_target =
      destination->profile_line_window_enabled ||
              destination->profile_history_target != 0
          ? 0
          : (prototype::large_document_profile_pending_view_edit()
                 ? 1
                 : prototype::large_document_profile_interaction_count());
  destination->profile_interaction_completed = 0;
  destination->profile_interaction_waiting_for_save = false;
  destination->profile_interaction_target_line = 0;
  destination->profile_interaction_insert_text.clear();
  destination->profile_interaction_started = false;
  destination->profile_interaction_action_active = false;
  destination->profile_interaction_is_navigation = false;
  destination->profile_interaction_view_ready = false;
  destination->profile_interaction_operation_ready = false;
  destination->profile_interaction_started_at.reset();
  destination->profile_interaction_navigation_ms.clear();
  destination->profile_interaction_edit_ms.clear();
  destination->profile_interaction_expected_view.clear();
  destination->profile_history_completed = 0;
  destination->profile_history_mixed_edits =
      prototype::large_document_profile_history_mixed_edits();
  destination->profile_history_expected_view_hash = 0;
  destination->profile_history_expected_view_bytes = 0;
  destination->profile_history_expected_source_bytes = 0;
  destination->profile_history_phase = LargeHistoryProfilePhase::edit;
  destination->profile_history_started = false;
  destination->profile_history_action_active = false;
  destination->profile_history_view_ready = false;
  destination->profile_history_operation_ready = false;
  destination->profile_history_finished = false;
  destination->profile_history_phase_started_at.reset();
  destination->profile_pending_view_edit_started = false;
  destination->large_document_restore_focus_after_edit = false;
  destination->large_document_restore_focus_after_navigation = false;
  destination->external_change_detected = false;
  destination->draft_id.clear();
  active_open_document_ = destination;
  document_ = &destination->document;
  stop_file_watch();
  start_file_watch(document_->path());

  if (!defer_initial_view) {
    sync_text_area();
    if (text_area_ != nullptr)
      (void)plainroot_ui_widget_accessibility_perform_action_v1(
          text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
    set_status(_("File opened."));
  }
  return true;
}

void EditorUi::finish_initial_large_document_open() {
  auto *opened = active_open_document_;
  if (opened == nullptr || !opened->large_document_initial_view_pending)
    return;

  opened->large_document_initial_view_pending = false;
  open_pending_ = false;
  pending_open_path_.clear();
  pending_open_is_draft_ = false;
  pending_open_draft_id_.clear();
  pending_open_replaces_active_ = false;
  if (restoring_session_)
    restore_has_opened_document_ = true;
  update_sidebar_selection();
}

} // namespace plainroot::editor
