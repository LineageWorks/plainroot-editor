#include "editor_ui.hpp"
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
#include "large_document_profile.hpp"
#endif

#include <plainroot/i18n/i18n.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <new>
#include <string_view>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

std::uint32_t length(const char* text) {
  return static_cast<std::uint32_t>(std::string_view(text).size());
}

}  // namespace

bool EditorUi::current_document_is_large() const {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  return active_large_document() != nullptr;
#else
  return false;
#endif
}

bool EditorUi::current_large_document_busy() const {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (const auto *large = active_large_document(); large != nullptr)
    return large->operation_pending() || large->save_pending() ||
           large->search_pending() || large->stream_pending() ||
           (active_open_document_ != nullptr &&
            active_open_document_->pending_large_clipboard_fd >= 0);
#endif
  return false;
}

bool EditorUi::current_document_dirty() const {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (const auto *large = active_large_document(); large != nullptr)
    return large->dirty();
#endif
  return document_ != nullptr && document_->dirty();
}

bool EditorUi::current_document_has_content() const {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (const auto *large = active_large_document(); large != nullptr)
    return large->progress().source_size_bytes != 0;
#endif
  return document_ != nullptr && !document_->text().empty();
}

void EditorUi::button_activated(void* user_data, plainroot_ui_widget* widget) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr) self->activate_button(widget);
}

void EditorUi::tree_event(void* user_data, plainroot_ui_widget* tree,
                          const plainroot_ui_tree_event_v1* event) {
  (void)tree;
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr) self->handle_tree_event(event);
}

void EditorUi::text_selection_changed(void* user_data,
                                      plainroot_ui_widget* widget) noexcept {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr || self->syncing_text_ || widget != self->text_area_ ||
      self->document_ == nullptr || self->open_pending_ ||
      self->current_document_is_large())
    return;
  Selection selection{};
  if (plainroot_ui_text_area_get_selection_v1(widget, &selection.anchor,
                                             &selection.cursor) !=
      PLAINROOT_UI_RESULT_OK)
    return;
  const auto previous = self->document_->selection();
  if (selection.anchor == previous.anchor && selection.cursor == previous.cursor)
    return;
  self->document_->set_selection(selection);
  try {
    self->update_status_position();
  } catch (const std::bad_alloc&) {
    // The document keeps its new selection even if the status cannot redraw.
  }
}

void EditorUi::text_changed(void* user_data, plainroot_ui_widget* widget) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr || self->syncing_text_ || widget != self->text_area_ ||
      self->document_ == nullptr || self->open_pending_)
    return;
  const char* utf8 = nullptr;
  std::uint32_t utf8_length = 0;
  std::size_t anchor = 0;
  std::size_t cursor = 0;
  if (plainroot_ui_text_field_get_text_v1(widget, &utf8, &utf8_length) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_text_area_get_selection_v1(widget, &anchor, &cursor) !=
          PLAINROOT_UI_RESULT_OK) {
    self->set_status(_("The document change could not be recorded."));
    return;
  }
  const std::string_view next_text(utf8, utf8_length);
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (auto *large = self->active_large_document(); large != nullptr) {
    const auto edit_started = prototype::LargeDocumentProfileClock::now();
    const auto result = large->replace_view(next_text, {anchor, cursor});
    if (result != prototype::RequestStatus::queued) {
      self->sync_text_area();
      self->set_status(_("The document change could not be recorded."));
      return;
    }
    if (large->operation_pending()) {
      if (prototype::large_document_profile_enabled())
        self->active_open_document_->profile_edit_started_at = edit_started;
      self->active_open_document_->large_document_restore_focus_after_edit =
          true;
    }
    return;
  }
#endif
  const bool was_dirty = self->document_->dirty();
  const bool content_changed = self->document_->text() != next_text;
  if (!self->document_->accept_widget_edit(next_text, {anchor, cursor})) {
    self->set_status(_("The document change could not be recorded."));
    return;
  }
  self->update_title();
  self->update_status_position();
  if (was_dirty != self->document_->dirty())
    self->refresh_open_documents();
  if (content_changed) {
    self->update_active_draft();
    self->schedule_highlight();
  }
}

void EditorUi::activate_button(plainroot_ui_widget* widget) {
  if (widget == unsaved_save_button_ ||
      widget == unsaved_discard_button_ ||
      widget == unsaved_cancel_button_) {
    unsaved_choice_ = widget == unsaved_save_button_
                          ? UnsavedChoice::save
                          : widget == unsaved_discard_button_
                                ? UnsavedChoice::discard
                                : UnsavedChoice::cancel;
    if (plainroot_ui_context_dismiss_modal_v1(context_) !=
        PLAINROOT_UI_RESULT_OK) {
      unsaved_choice_ = UnsavedChoice::none;
      set_status(_("Unable to close the save decision dialog."));
    }
    return;
  }
  if (widget == folder_close_button_) {
    close_folder();
    return;
  }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (widget == cancel_clipboard_button_) {
    cancel_large_document_clipboard();
    return;
  }
#endif
  if (widget == file_navigation_button_) {
    toggle_file_navigation();
    return;
  }
  if (widget == navigation_sheet_close_button_) {
    dismiss_file_navigation();
    return;
  }
  if (widget == welcome_open_file_button_) {
    activate_file_action(FileAction::open);
    return;
  }
  if (widget == welcome_new_document_button_) {
    activate_file_action(FileAction::new_document);
    return;
  }
  if (widget == welcome_open_folder_button_) {
    activate_file_action(FileAction::open_folder);
    return;
  }
  if (open_pending_) return;
  if (const auto found = open_document_close_ids_.find(widget);
      found != open_document_close_ids_.end()) {
    request_close_open_document(found->second);
    return;
  }
  if (const auto found = recovery_draft_close_ids_.find(widget);
      found != recovery_draft_close_ids_.end()) {
    if (auto* opened = find_open_document_by_draft(found->second);
        opened != nullptr)
      request_close_open_document(opened->id);
    return;
  }
  if (const auto found = open_document_select_ids_.find(widget);
      found != open_document_select_ids_.end()) {
    if (activate_open_document(found->second))
      close_file_navigation_after_selection(true);
    return;
  }
  if (const auto found = recovery_draft_ids_.find(widget);
      found != recovery_draft_ids_.end()) {
    if (const auto* open = find_open_document_by_draft(found->second);
        open != nullptr) {
      (void)activate_open_document(open->id);
    } else {
      open_recovery_draft_now(found->second);
    }
    close_file_navigation_after_selection(true);
    return;
  }
  if (document_ == nullptr &&
      (widget == undo_button_ || widget == redo_button_ ||
       widget == find_button_ || widget == go_to_line_button_ ||
       widget == revert_button_)) {
    set_status(_("No file is open."));
    return;
  }
  if (widget == undo_button_) {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    if (auto *large = active_large_document(); large != nullptr) {
      const auto result = large->undo();
      if (result == prototype::RequestStatus::queued)
        (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
      else
        set_status(_("Nothing to undo."));
      return;
    }
#endif
    Selection selection;
    if (document_->undo(&selection)) {
      document_->set_selection(selection);
      sync_text_area();
      set_status(_("Edit undone."));
    } else {
      set_status(_("Nothing to undo."));
    }
    return;
  }
  if (widget == redo_button_) {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    if (auto *large = active_large_document(); large != nullptr) {
      const auto result = large->redo();
      if (result == prototype::RequestStatus::queued)
        (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
      else
        set_status(_("Nothing to redo."));
      return;
    }
#endif
    Selection selection;
    if (document_->redo(&selection)) {
      document_->set_selection(selection);
      sync_text_area();
      set_status(_("Edit redone."));
    } else {
      set_status(_("Nothing to redo."));
    }
    return;
  }
  if (widget == find_button_) {
    show_find_panel();
    return;
  }
  if (widget == go_to_line_button_) {
    show_go_to_line_prompt();
    return;
  }
  if (widget == revert_button_) {
    if (!current_document_dirty()) {
      set_status(_("The document has no unsaved changes."));
      return;
    }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    if (auto *large = active_large_document(); large != nullptr) {
      if (large->revert() == prototype::RequestStatus::queued) {
        (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
        set_status(_("Please wait for the current file operation to finish."));
      } else {
        set_status(_("The document change could not be recorded."));
      }
      return;
    }
#endif
    discard_active_draft();
    document_->revert();
    active_open_document_->pending_overwrite_path.clear();
    sync_text_area();
    set_status(_("Changes reverted."));
    return;
  }
  if (widget == prompt_accept_button_) {
    accept_prompt();
    return;
  }
  if (widget == find_close_button_) {
    dismiss_find_panel();
    return;
  }
  if (widget == prompt_cancel_button_) {
    (void)plainroot_ui_context_dismiss_modal_v1(context_);
    return;
  }
  if (widget == find_next_button_) {
    find_next();
    return;
  }
  if (widget == find_cancel_search_button_) {
    cancel_large_document_search();
    return;
  }
  if (widget == replace_current_button_) {
    replace_current();
    return;
  }
  if (widget == replace_all_button_) replace_all();
}

void EditorUi::shortcut_activated(
    void* user_data, plainroot_toolkit_application*,
    plainroot_toolkit_window*, const char* action_id) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr) self->handle_shortcut(action_id);
}

void EditorUi::handle_shortcut(const char* action_id) {
  if (action_id == nullptr) return;
  const std::string_view action(action_id);
  if (action == "new") activate_file_action(FileAction::new_document);
  else if (action == "open") activate_file_action(FileAction::open);
  else if (action == "save") activate_file_action(FileAction::save);
  else if (action == "save-as") activate_file_action(FileAction::save_as);
  else if (action == "undo") activate_button(undo_button_);
  else if (action == "redo") activate_button(redo_button_);
  else if (action == "find") activate_button(find_button_);
  else if (action == "dismiss-find") dismiss_find_panel();
  else if (action == "replace") {
    if (document_ == nullptr)
      set_status(_("No file is open."));
    else
      show_find_panel();
  }
  else if (action == "go-to-line") activate_button(go_to_line_button_);
  else if (action == "toggle-files") toggle_file_navigation();
}

int EditorUi::close_requested(void* user_data,
                              plainroot_toolkit_window*) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr) return 1;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  const auto pending_large_operation = std::find_if(
      self->open_documents_.begin(), self->open_documents_.end(),
      [](const auto &document) {
        return document->large_document != nullptr &&
               (document->large_document->operation_pending() ||
                document->large_document->save_pending() ||
                document->large_document->stream_pending() ||
                document->pending_large_clipboard_fd >= 0);
      });
  if (pending_large_operation != self->open_documents_.end()) {
    self->set_status(_("Please wait for the current file operation to finish."));
    return 0;
  }
#endif
  const auto untracked_draft = std::find_if(
      self->open_documents_.begin(), self->open_documents_.end(),
      [](const auto& document) {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
        const bool dirty = document->large_document != nullptr
                               ? document->large_document->dirty()
                               : document->document.dirty();
#else
        const bool dirty = document->document.dirty();
#endif
        return !document->document.has_path() && dirty &&
               document->draft_id.empty();
      });
  if (untracked_draft != self->open_documents_.end()) {
    const auto id = (*untracked_draft)->id;
    if (!self->activate_open_document(id)) return 0;
    self->begin_deferred_action(FileAction::exit);
    return 0;
  }
  const auto dirty_file = std::find_if(
      self->open_documents_.begin(), self->open_documents_.end(),
      [](const auto& document) {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
        const bool dirty = document->large_document != nullptr
                               ? document->large_document->dirty()
                               : document->document.dirty();
#else
        const bool dirty = document->document.dirty();
#endif
        return document->document.has_path() && dirty;
      });
  if (dirty_file != self->open_documents_.end()) {
    const auto id = (*dirty_file)->id;
    if (!self->activate_open_document(id)) return 0;
    self->begin_deferred_action(FileAction::exit);
    return 0;
  }

  bool has_drafts = false;
  for (const auto& document : self->open_documents_) {
    if (document->document.has_path() || document->draft_id.empty()) continue;
    has_drafts = true;
    if (!self->draft_store_.schedule(document->draft_id,
                                     document->document.text(), true)) {
      self->set_status(_("Unable to save the recovery draft."));
      return 0;
    }
  }
  if (has_drafts) {
    self->draft_store_.flush();
    if (self->draft_store_.take_error().has_value()) {
      self->set_status(_("Unable to save the recovery draft."));
      return 0;
    }
  }
  self->persist_session_state();
  return 1;
}

void EditorUi::set_status(const char* message) {
  if (status_label_ != nullptr && message != nullptr)
    (void)plainroot_ui_widget_set_text_v1(status_label_, message,
                                          length(message));
  if (window_ != nullptr)
    (void)plainroot_toolkit_window_request_redraw(window_);
}

void EditorUi::update_title() {
  if (app_bar_ == nullptr) return;
  std::string title = _("Plainroot Editor");
  if (document_ != nullptr) {
    if (document_->has_path()) {
      const auto filename =
          std::filesystem::path(document_->path()).filename().native();
      title = filename.empty() ? document_->path() : filename;
    } else {
      title = _("Untitled");
    }
    if (current_document_dirty()) title += " *";
    title += " — ";
    title += _("Plainroot Editor");
  } else {
    dismiss_find_panel(false);
  }
  (void)plainroot_toolkit_app_bar_set_title_v1(
      app_bar_, title.c_str(), static_cast<std::uint32_t>(title.size()));
  const bool has_document = document_ != nullptr &&
                            active_open_document_ != nullptr;
  const bool standard_document = has_document && !current_document_is_large();
  (void)plainroot_ui_widget_set_enabled_v1(view_menu_markdown_item_, standard_document);
  (void)plainroot_ui_widget_set_enabled_v1(view_menu_highlight_item_, standard_document);
  const char* save_label =
      has_document && !active_open_document_->pending_overwrite_path.empty()
          ? _("Overwrite")
          : _("Save");
  (void)plainroot_ui_widget_set_text_v1(
      file_menu_save_item_, save_label,
      static_cast<std::uint32_t>(std::strlen(save_label)));
  for (auto* item : {file_menu_reload_item_, file_menu_save_item_,
                     file_menu_save_as_item_, file_menu_close_item_,
                     undo_button_, redo_button_, find_button_,
                     go_to_line_button_, revert_button_}) {
    if (item != nullptr) {
      const bool supported =
          item == revert_button_ ? standard_document : has_document;
      (void)plainroot_ui_widget_set_enabled_v1(item, supported ? 1 : 0);
    }
  }
}

void EditorUi::update_status_position() {
  if (status_label_ == nullptr) return;
  if (document_ == nullptr || active_open_document_ == nullptr) {
    set_status(_("No file is open."));
    return;
  }
  if (!active_open_document_->pending_overwrite_path.empty()) {
    set_status(_("File changed on disk. Press Overwrite to replace it."));
    return;
  }
  if (active_open_document_->external_change_detected) {
    set_status(_("File changed on disk"));
    return;
  }
  if (document_->has_path() && !active_open_document_->file_watch_available) {
    set_status(_("File change monitoring unavailable"));
    return;
  }

#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (active_large_document() != nullptr) {
    const auto *large = active_large_document();
    const auto &visible = large->viewport_text();
    const std::size_t cursor =
        std::min(large->selection().cursor, visible.size());
    std::size_t line = static_cast<std::size_t>(large->first_line());
    std::size_t line_start = 0;
    for (std::size_t index = 0; index < cursor; ++index) {
      if (visible[index] == '\n') {
        ++line;
        line_start = index + 1;
      }
    }
    std::size_t column = 1;
    for (std::size_t index = line_start; index < cursor; ++index)
      if ((static_cast<unsigned char>(visible[index]) & 0xc0U) != 0x80U)
        ++column;
    const bool ascii = std::all_of(
        visible.begin(), visible.end(), [](unsigned char value) {
          return value < 0x80U;
        });
    char position[128]{};
    const char *format = ascii ? _("Line %zu, column %zu · ASCII")
                               : _("Line %zu, column %zu · UTF-8");
    std::snprintf(position, sizeof(position), format, line, column);
    std::string status(position);
    if (current_document_dirty()) status += std::string(" · ") + _("Modified");
    set_status(status.c_str());
    return;
  }
#endif

  std::size_t line = 1;
  std::size_t column = 1;
  document_->line_column(document_->selection().cursor, &line, &column);
  char position[128]{};
  const char* format = document_->ascii_only()
                           ? _("Line %zu, column %zu · ASCII")
                           : _("Line %zu, column %zu · UTF-8");
  std::snprintf(position, sizeof(position), format, line, column);

  std::string status(position);
  if (current_document_dirty()) status += std::string(" · ") + _("Modified");
  set_status(status.c_str());
}

void EditorUi::sync_text_area() {
  if (text_area_ == nullptr) return;
  cancel_highlight();
  syncing_text_ = true;
  if (document_ == nullptr) {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    (void)plainroot_ui_widget_set_input_callbacks_v1(
        text_area_, nullptr, nullptr, nullptr, nullptr);
    (void)plainroot_ui_widget_set_input_callbacks_v1(
        large_document_line_seek_slider_, nullptr, nullptr, nullptr, nullptr);
    large_document_line_seek_pointer_dragging_ = false;
    (void)plainroot_ui_widget_set_visible_v1(
        large_document_line_seek_slider_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(
        large_document_line_seek_slider_, 0);
#endif
    (void)plainroot_ui_widget_set_visible_v1(text_area_, 0);
    (void)plainroot_ui_widget_set_visible_v1(welcome_view_, 1);
    (void)plainroot_ui_widget_set_text_v1(text_area_, "", 0);
    (void)plainroot_ui_text_area_set_selection_v1(text_area_, 0, 0);
    (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
    syncing_text_ = false;
    update_title();
    update_status_position();
    update_sidebar_selection();
    refresh_open_documents();
    persist_session_state();
    focus_welcome_action();
    return;
  }
  (void)plainroot_ui_widget_set_visible_v1(welcome_view_, 0);
  (void)plainroot_ui_widget_set_visible_v1(text_area_, 1);
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (active_large_document() != nullptr) {
    const bool profile_sync = prototype::large_document_profile_enabled();
    auto phase_started = std::chrono::steady_clock::now();
    const auto log_sync_phase = [&](const char *phase) {
      if (!profile_sync) return;
      const double elapsed_ms = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() -
                                    phase_started)
                                    .count();
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=large-document-sync-phase "
                   "phase=%s elapsed_ms=%.3f\n",
                   phase, elapsed_ms);
      phase_started = std::chrono::steady_clock::now();
    };
    (void)plainroot_ui_widget_set_input_callbacks_v1(
        text_area_, large_document_input, large_document_text_input,
        large_document_scroll, this);
    (void)plainroot_ui_widget_set_input_callbacks_v1(
        large_document_line_seek_slider_, large_document_line_seek_input,
        nullptr, nullptr, this);
    sync_large_document_text_area();
    log_sync_phase("large-document-text-area");
    flush_large_document_line_seek(*active_open_document_);
    log_sync_phase("line-seek");
    syncing_text_ = false;
    update_title();
    log_sync_phase("title");
    update_status_position();
    log_sync_phase("status-position");
    update_sidebar_selection();
    log_sync_phase("sidebar-selection");
    update_active_draft();
    log_sync_phase("active-draft");
    refresh_open_documents();
    log_sync_phase("open-documents");
    persist_session_state();
    log_sync_phase("session-persistence");
    return;
  }
  (void)plainroot_ui_widget_set_input_callbacks_v1(
      text_area_, nullptr, nullptr, nullptr, nullptr);
  (void)plainroot_ui_widget_set_input_callbacks_v1(
      large_document_line_seek_slider_, nullptr, nullptr, nullptr, nullptr);
  large_document_line_seek_pointer_dragging_ = false;
  (void)plainroot_ui_widget_set_visible_v1(
      large_document_line_seek_slider_, 0);
  (void)plainroot_ui_widget_set_enabled_v1(
      large_document_line_seek_slider_, 0);
#endif
  const auto& text = document_->text();
  const auto text_result = plainroot_ui_widget_set_text_v1(
      text_area_, text.data(), static_cast<std::uint32_t>(text.size()));
  if (text_result != PLAINROOT_UI_RESULT_OK) {
    // Never leave another document's contents visible under the new title.
    (void)plainroot_ui_widget_set_text_v1(text_area_, "", 0);
    (void)plainroot_ui_text_area_set_selection_v1(text_area_, 0, 0);
    (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
    syncing_text_ = false;
    update_title();
    update_status_position();
    update_sidebar_selection();
    update_active_draft();
    refresh_open_documents();
    persist_session_state();
    set_status(_("Unable to display the document."));
    return;
  }
  (void)plainroot_ui_widget_set_enabled_v1(text_area_, open_pending_ ? 0 : 1);
  const auto selection = document_->selection();
  (void)plainroot_ui_text_area_set_selection_v1(
      text_area_, selection.anchor, selection.cursor);
  syncing_text_ = false;
  schedule_highlight();
  update_title();
  update_status_position();
  update_sidebar_selection();
  update_active_draft();
  refresh_open_documents();
  persist_session_state();
}

void EditorUi::open_initial_path(const std::string& path) {
  if (!path.empty()) {
    if (has_restored_session_ && !restored_session_.folder_path.empty()) {
      restoring_session_ = true;
      start_folder_listing(restored_session_.folder_path);
      restoring_session_ = false;
    }
    has_restored_session_ = false;
    submit_open_path(path, true);
    return;
  }
  if (has_restored_session_) {
    restore_session();
    focus_welcome_action();
    return;
  }
  focus_welcome_action();
}

}  // namespace plainroot::editor
