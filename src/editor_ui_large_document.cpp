#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/widgets.h>

#include <algorithm>
#include <cstdio>
#include <utility>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

}  // namespace

prototype::LargeDocumentSession *EditorUi::active_large_document() const {
  return active_open_document_ == nullptr
             ? nullptr
             : active_open_document_->large_document.get();
}

bool EditorUi::start_large_document(std::string path, bool replace_active) {
  if (!prototype::large_document_preview_enabled()) return false;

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
        path, filesystem_wakeup, this);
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
  destination->profile_first_view_started_at =
      profile_pending_large_open_started_at_;
  destination->profile_index_started_at =
      std::move(profile_pending_large_open_started_at_);
  destination->profile_navigation_started_at.reset();
  destination->profile_navigation_target_line = 0;
  destination->profile_edit_started_at.reset();
  destination->profile_save_started_at.reset();
  destination->profile_line_window_enabled =
      prototype::large_document_profile_line_windows();
  destination->profile_line_window_phase =
      LargeLineWindowProfilePhase::waiting_for_index;
  destination->profile_line_window_row_start = 0;
  destination->profile_line_window_expected_cursor = 0;
  destination->profile_line_window_original_view.clear();
  destination->profile_line_window_expected_view.clear();
  destination->profile_line_window_save_as_path.clear();
  destination->profile_line_window_started_at =
      destination->profile_line_window_enabled
          ? std::optional<prototype::LargeDocumentProfileClock::time_point>(
                prototype::LargeDocumentProfileClock::now())
          : std::nullopt;
  destination->profile_line_window_action_started_at.reset();
  if (destination->profile_line_window_enabled)
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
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
  destination->profile_search_cancel_requested_at.reset();
  destination->profile_search_cancel_ui_ms.clear();
  if (destination->profile_search_cancel_target != 0) {
    try {
      destination->profile_search_cancel_ui_ms.reserve(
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
  destination->profile_history_phase =
      LargeHistoryProfilePhase::edit;
  destination->profile_history_started = false;
  destination->profile_history_action_active = false;
  destination->profile_history_view_ready = false;
  destination->profile_history_operation_ready = false;
  destination->profile_history_finished = false;
  destination->profile_history_phase_started_at.reset();
  destination->profile_pending_view_edit_started = false;
  destination->large_document_restore_focus_after_edit = false;
  destination->external_change_detected = false;
  destination->draft_id.clear();
  active_open_document_ = destination;
  document_ = &destination->document;
  stop_file_watch();
  start_file_watch(document_->path());
  sync_text_area();
  if (text_area_ != nullptr)
    (void)plainroot_ui_widget_accessibility_perform_action_v1(
        text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
  set_status(_("File opened."));
  return true;
}

plainroot_ui_result_v1 EditorUi::large_document_input(
    void *user_data, plainroot_ui_widget *widget,
    const plainroot_ui_event_v1 *event, uint8_t *handled) {
  auto *self = static_cast<EditorUi *>(user_data);
  if (handled != nullptr) *handled = 0;
  if (self == nullptr || widget != self->text_area_ || event == nullptr ||
      handled == nullptr)
    return PLAINROOT_UI_RESULT_OK;
  auto *session = self->active_large_document();
  if (session == nullptr) return PLAINROOT_UI_RESULT_OK;
  if (event->type == PLAINROOT_UI_EVENT_POINTER_DOWN) {
    session->clear_document_selection();
    return PLAINROOT_UI_RESULT_OK;
  }
  if (event->type != PLAINROOT_UI_EVENT_KEY_DOWN)
    return PLAINROOT_UI_RESULT_OK;
  std::size_t anchor = 0;
  std::size_t cursor = 0;
  if (plainroot_ui_text_area_get_selection_v1(widget, &anchor, &cursor) ==
      PLAINROOT_UI_RESULT_OK)
    session->set_selection({anchor, cursor});

  const bool selection_is_offscreen =
      session->selection_extends_past_viewport() ||
      session->document_selection_is_all();
  if (event->key == PLAINROOT_UI_KEY_SELECT_ALL) {
    *handled = 1;
    if (session->select_all()) {
      self->sync_large_document_text_area(false);
    } else {
      self->set_status(_("Please wait for the document index to finish before "
                         "selecting all."));
    }
    return PLAINROOT_UI_RESULT_OK;
  }
  if (selection_is_offscreen &&
      (event->key == PLAINROOT_UI_KEY_BACKSPACE ||
       event->key == PLAINROOT_UI_KEY_DELETE)) {
    *handled = 1;
    if (session->replace_document_selection({}) ==
        prototype::RequestStatus::queued) {
      (void)plainroot_ui_widget_set_enabled_v1(widget, 0);
      self->set_status(
          _("Please wait for the current file operation to finish."));
    } else {
      self->set_status(_("This long-line selection cannot be edited yet."));
    }
    return PLAINROOT_UI_RESULT_OK;
  }
  if (selection_is_offscreen && event->key == PLAINROOT_UI_KEY_ENTER) {
    *handled = 1;
    if (session->replace_document_selection("\n") ==
        prototype::RequestStatus::queued) {
      (void)plainroot_ui_widget_set_enabled_v1(widget, 0);
      self->set_status(
          _("Please wait for the current file operation to finish."));
    } else {
      self->set_status(_("This long-line selection cannot be edited yet."));
    }
    return PLAINROOT_UI_RESULT_OK;
  }
  if (selection_is_offscreen &&
      (event->key == PLAINROOT_UI_KEY_COPY ||
       event->key == PLAINROOT_UI_KEY_CUT)) {
    *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT;
    (void)self->queue_large_document_clipboard(
        event->key == PLAINROOT_UI_KEY_CUT);
    return PLAINROOT_UI_RESULT_OK;
  }

  if ((event->modifiers & PLAINROOT_UI_MODIFIER_SHIFT) != 0 &&
      (event->key == PLAINROOT_UI_KEY_LEFT ||
       event->key == PLAINROOT_UI_KEY_RIGHT)) {
    const int direction = event->key == PLAINROOT_UI_KEY_LEFT ? -1 : 1;
    if (session->navigate_line_window(cursor, direction, true) ==
        prototype::RequestStatus::queued) {
      *handled = 1;
      self->sync_large_document_text_area(false);
      return PLAINROOT_UI_RESULT_OK;
    }
    return PLAINROOT_UI_RESULT_OK;
  }
  if ((event->modifiers & PLAINROOT_UI_MODIFIER_SHIFT) != 0 &&
      (event->key == PLAINROOT_UI_KEY_PAGE_UP ||
       event->key == PLAINROOT_UI_KEY_PAGE_DOWN)) {
    *handled = 1;
    const std::int64_t delta =
        event->key == PLAINROOT_UI_KEY_PAGE_UP ? -48 : 48;
    if (session->extend_selection_lines(delta) ==
        prototype::RequestStatus::queued)
      self->sync_large_document_text_area(false);
    else
      self->set_status(
          _("Selection cannot be extended from this position yet."));
    return PLAINROOT_UI_RESULT_OK;
  }
  if (event->key == PLAINROOT_UI_KEY_ENTER &&
      session->line_window_active_at(cursor)) {
    *handled = 1;
    return PLAINROOT_UI_RESULT_OK;
  }
  if ((event->modifiers & PLAINROOT_UI_MODIFIER_SHIFT) != 0)
    return PLAINROOT_UI_RESULT_OK;
  int window_direction = 2;
  if (event->key == PLAINROOT_UI_KEY_LEFT)
    window_direction = -1;
  else if (event->key == PLAINROOT_UI_KEY_RIGHT)
    window_direction = 1;
  else if (event->key == PLAINROOT_UI_KEY_ENTER)
    window_direction = 0;
  if (window_direction != 2) {
    const auto window_result =
        session->navigate_line_window(cursor, window_direction);
    if (window_result == prototype::RequestStatus::queued) {
      *handled = 1;
      self->sync_large_document_text_area(false);
      return PLAINROOT_UI_RESULT_OK;
    }
  }
  std::int64_t delta = 0;
  if (event->key == PLAINROOT_UI_KEY_PAGE_UP)
    delta = -48;
  else if (event->key == PLAINROOT_UI_KEY_PAGE_DOWN)
    delta = 48;
  else
    return PLAINROOT_UI_RESULT_OK;
  const std::uint64_t previous_first_line = session->first_line();
  const auto result = session->navigate_lines(delta);
  if (result == prototype::RequestStatus::queued) {
    *handled = 1;
    if (session->first_line() != previous_first_line)
      self->sync_large_document_text_area(false);
    if (session->first_line() != previous_first_line &&
        prototype::large_document_profile_enabled()) {
      self->active_open_document_->profile_navigation_started_at =
          prototype::LargeDocumentProfileClock::now();
      self->active_open_document_->profile_navigation_target_line =
          session->first_line();
    }
  }
  return PLAINROOT_UI_RESULT_OK;
}

plainroot_ui_result_v1 EditorUi::large_document_text_input(
    void *user_data, plainroot_ui_widget *widget, const char *utf8,
    uint32_t utf8_length, uint8_t *handled) {
  auto *self = static_cast<EditorUi *>(user_data);
  if (handled != nullptr) *handled = 0;
  if (self == nullptr || widget != self->text_area_ || handled == nullptr)
    return PLAINROOT_UI_RESULT_OK;
  auto *session = self->active_large_document();
  if (session == nullptr) return PLAINROOT_UI_RESULT_OK;
  std::size_t anchor = 0;
  std::size_t cursor = 0;
  if (plainroot_ui_text_area_get_selection_v1(widget, &anchor, &cursor) ==
      PLAINROOT_UI_RESULT_OK)
    session->set_selection({anchor, cursor});
  if (session->selection_extends_past_viewport() ||
      session->document_selection_is_all()) {
    *handled = 1;
    if (utf8 == nullptr) {
      self->set_status(_("This long-line selection cannot be edited yet."));
      return PLAINROOT_UI_RESULT_OK;
    }
    if (session->replace_document_selection(
            std::string_view(utf8, utf8_length)) ==
        prototype::RequestStatus::queued) {
      (void)plainroot_ui_widget_set_enabled_v1(widget, 0);
      self->set_status(
          _("Please wait for the current file operation to finish."));
    } else {
      self->set_status(_("This long-line selection cannot be edited yet."));
    }
  }
  return PLAINROOT_UI_RESULT_OK;
}

plainroot_ui_result_v1 EditorUi::large_document_scroll(
    void *user_data, plainroot_ui_widget *widget, float delta_x,
    float delta_y, uint8_t *handled) {
  (void)delta_x;
  auto *self = static_cast<EditorUi *>(user_data);
  if (handled != nullptr) *handled = 0;
  if (self == nullptr || widget != self->text_area_ || handled == nullptr ||
      delta_y == 0.0F)
    return PLAINROOT_UI_RESULT_OK;
  auto *session = self->active_large_document();
  if (session == nullptr) return PLAINROOT_UI_RESULT_OK;
  std::size_t anchor = 0;
  std::size_t cursor = 0;
  if (plainroot_ui_text_area_get_selection_v1(widget, &anchor, &cursor) ==
      PLAINROOT_UI_RESULT_OK)
    session->set_selection({anchor, cursor});
  const std::uint64_t previous_first_line = session->first_line();
  const auto result = session->navigate_lines(delta_y > 0.0F ? 3 : -3);
  if (result == prototype::RequestStatus::queued) {
    *handled = 1;
    if (session->first_line() != previous_first_line)
      self->sync_large_document_text_area(false);
    if (session->first_line() != previous_first_line &&
        prototype::large_document_profile_enabled()) {
      self->active_open_document_->profile_navigation_started_at =
          prototype::LargeDocumentProfileClock::now();
      self->active_open_document_->profile_navigation_target_line =
          session->first_line();
    }
  }
  return PLAINROOT_UI_RESULT_OK;
}

void EditorUi::sync_large_document_text_area(bool sync_text) {
  auto *session = active_large_document();
  if (session == nullptr || text_area_ == nullptr) return;
  const bool previous_syncing_text = syncing_text_;
  if (sync_text) syncing_text_ = true;
  if (sync_text) {
    const auto &text = session->viewport_text();
    const auto text_result = plainroot_ui_widget_set_text_v1(
        text_area_, text.data(), static_cast<std::uint32_t>(text.size()));
    if (text_result != PLAINROOT_UI_RESULT_OK) {
      (void)plainroot_ui_widget_set_text_v1(text_area_, "", 0);
      (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
      syncing_text_ = previous_syncing_text;
      set_status(_("Unable to display the document."));
      return;
    }
  }
  const Selection selection = session->selection();
  (void)plainroot_ui_text_area_set_selection_v1(
      text_area_, selection.anchor, selection.cursor);
  (void)plainroot_ui_widget_set_enabled_v1(
      text_area_, session->viewport_ready() &&
                      session->can_accept_view_edits() &&
                      !session->save_pending() && !session->search_pending()
                  ? 1
                  : 0);
  syncing_text_ = previous_syncing_text;
  if (session->viewport_ready() && !session->operation_pending() &&
      !session->save_pending() && active_open_document_ != nullptr &&
      active_open_document_->large_document_restore_focus_after_edit) {
    (void)plainroot_ui_widget_accessibility_perform_action_v1(
        text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
    active_open_document_->large_document_restore_focus_after_edit = false;
  }
}

bool EditorUi::replace_large_document_selection(
    std::string_view needle, std::string_view replacement) {
  auto *session = active_large_document();
  auto *opened = active_open_document_;
  if (session == nullptr || opened == nullptr || needle.empty()) return false;

  std::size_t anchor = 0;
  std::size_t cursor = 0;
  if (plainroot_ui_text_area_get_selection_v1(text_area_, &anchor, &cursor) !=
      PLAINROOT_UI_RESULT_OK)
    return false;
  session->set_selection({anchor, cursor});
  if (session->selection_extends_past_viewport()) {
    restore_large_document_replace_controls(*opened);
    set_status(_("Copy and Replace Current are not available for selections "
                 "beyond the visible text window yet."));
    return true;
  }
  const auto selection = session->selection();
  const std::size_t begin = std::min(selection.anchor, selection.cursor);
  const std::size_t end = std::max(selection.anchor, selection.cursor);
  const std::string_view visible = session->viewport_text();
  if (begin == end || end > visible.size() || end - begin != needle.size() ||
      visible.substr(begin, end - begin) != needle)
    return false;

  if (replacement == needle) {
    restore_large_document_replace_controls(*opened);
    set_status(_("Match selected."));
    return true;
  }

  std::string updated;
  try {
    updated.reserve(visible.size() - needle.size() + replacement.size());
    updated.append(visible.substr(0, begin));
    updated.append(replacement);
    updated.append(visible.substr(end));
  } catch (...) {
    return false;
  }

  const Selection next{begin + replacement.size(), begin + replacement.size()};
  const bool previous_syncing_text = syncing_text_;
  syncing_text_ = true;
  const auto text_result = plainroot_ui_widget_set_text_v1(
      text_area_, updated.data(), static_cast<std::uint32_t>(updated.size()));
  syncing_text_ = previous_syncing_text;
  if (text_result != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_text_area_set_selection_v1(
          text_area_, next.anchor, next.cursor) != PLAINROOT_UI_RESULT_OK) {
    sync_large_document_text_area();
    return false;
  }

  if (session->replace_view(updated, next) !=
      prototype::RequestStatus::queued) {
    sync_large_document_text_area();
    return false;
  }

  opened->large_replace_state = LargeReplaceState::applying;
  (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
  (void)plainroot_ui_widget_set_enabled_v1(find_next_button_, 0);
  (void)plainroot_ui_widget_set_enabled_v1(replace_field_, 0);
  (void)plainroot_ui_widget_set_enabled_v1(replace_current_button_, 0);
  set_status(_("Please wait for the current file operation to finish."));
  return true;
}

void EditorUi::restore_large_document_replace_controls(OpenDocument& opened) {
  opened.large_replace_state = LargeReplaceState::none;
  opened.large_replace_needle.clear();
  opened.large_replace_text.clear();
  if (&opened != active_open_document_) return;
  sync_large_document_text_area(false);
  (void)plainroot_ui_widget_set_enabled_v1(find_next_button_, 1);
  (void)plainroot_ui_widget_set_enabled_v1(replace_field_, 1);
  (void)plainroot_ui_widget_set_enabled_v1(replace_current_button_, 1);
  (void)plainroot_ui_widget_set_enabled_v1(replace_all_button_, 0);
}

void EditorUi::finish_large_document_replace(OpenDocument& opened,
                                             bool success) {
  if (!success && &opened == active_open_document_)
    sync_large_document_text_area();
  restore_large_document_replace_controls(opened);
  if (&opened == active_open_document_)
    set_status(success ? _("Text replaced.")
                       : _("The replacement could not be applied."));
}

bool EditorUi::save_large_document_to(std::string path,
                                      bool allow_overwrite) {
  auto *session = active_large_document();
  if (session == nullptr || document_ == nullptr ||
      active_open_document_ == nullptr || path.empty())
    return false;
  if (session->save_pending() || session->operation_pending()) {
    set_status(_("Please wait for the current file operation to finish."));
    return false;
  }
  const auto result = session->save_as(path, allow_overwrite);
  if (result != prototype::RequestStatus::queued) {
    set_status(_("Unable to save this file."));
    return false;
  }
  active_open_document_->pending_large_save_path = std::move(path);
  if (prototype::large_document_profile_enabled())
    active_open_document_->profile_save_started_at =
        prototype::LargeDocumentProfileClock::now();
  (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
  set_status(_("Please wait for the current file operation to finish."));
  return true;
}

void EditorUi::dispatch_large_document_completions() {
  bool perform_action_after_revert = false;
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
        prototype::log_large_document_memory_profile(
            progress.failed ? "index-failed" : "index-complete",
            session->memory_profile());
        opened->profile_index_started_at.reset();
      }
    }
#endif
    prototype::SessionUpdate update;
    if (!session->take_update(&update)) {
      const auto progress = session->progress();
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
      if (!update.preserve_optimistic_edit)
        sync_large_document_text_area(
            !update.viewport_matches_submitted_edit);
      if (prototype::large_document_profile_enabled()) {
        const auto &viewport = session->viewport_text();
        const auto newline_count = static_cast<std::size_t>(
            std::count(viewport.begin(), viewport.end(), '\n'));
        const auto first_byte = viewport.empty()
                                    ? 0U
                                    : static_cast<unsigned char>(viewport[0]);
        std::fprintf(stderr,
                     "plainroot-editor-large-profile op=viewport-content "
                     "bytes=%zu newlines=%zu first_byte=%u\n",
                     viewport.size(), newline_count, first_byte);
      }
      if (!update.preserve_optimistic_edit) update_status_position();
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
      sync_large_document_text_area();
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
            resume_deferred_action_after_revert_)
          clear_deferred_action();
      } else if (update.operation == prototype::CompletionKind::undo) {
        set_status(_("Edit undone."));
      } else if (update.operation == prototype::CompletionKind::redo) {
        set_status(_("Edit redone."));
      } else if (update.operation == prototype::CompletionKind::revert) {
        set_status(_("Changes reverted."));
        discard_active_draft();
        if (resume_deferred_action_after_revert_) {
          resume_deferred_action_after_revert_ = false;
          perform_action_after_revert = true;
        }
      }
      update_title();
      update_status_position();
      refresh_open_documents();
      if (update.operation == prototype::CompletionKind::edit &&
          opened->profile_edit_started_at.has_value()) {
        prototype::log_large_document_profile(
            "edit-to-worker-completion",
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
            "save-to-worker-completion", *opened->profile_save_started_at,
            session->first_line(), session->progress().source_size_bytes,
            update.operation_succeeded);
        opened->profile_save_started_at.reset();
      }
      if (update.operation_succeeded) {
        Document saved_document;
        const auto result = saved_document.open_loaded_utf8(saved_path, {});
        if (result == PLAINROOT_CORE_FS_OK) {
          saved_path_ready = true;
          if (is_active) stop_file_watch();
          opened->document = std::move(saved_document);
          opened->external_change_detected = false;
          opened->pending_overwrite_path.clear();
          if (is_active) {
            document_ = &opened->document;
            start_file_watch(opened->document.path());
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
      if (is_active) sync_text_area();
      if (resume_deferred_action_after_save_) {
        if (update.save_result == PLAINROOT_CORE_FS_OK &&
            update.operation_succeeded && saved_path_ready && is_active)
          perform_deferred_action();
        else
          clear_deferred_action();
      }
    }
    if (update.source_failed && is_active) {
      if (opened->large_replace_state != LargeReplaceState::none)
        finish_large_document_replace(*opened, false);
      (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
      if (update.source_error == prototype::SourceError::source_changed)
        set_status(_("The source file changed in place. Reopen it before saving."));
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
          (void)plainroot_ui_widget_set_enabled_v1(replace_all_button_, 0);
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
    update_large_document_interaction_profile(*opened, *session, &update);
    update_large_document_search_cancel_profile(*opened, *session, &update);
    update_large_document_line_window_profile(*opened, *session);
  }
  if (perform_action_after_revert)
    perform_deferred_action();
}

}  // namespace plainroot::editor
