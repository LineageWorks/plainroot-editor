#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/ui/widgets.h>

#include <cstdio>
#include <string_view>

namespace plainroot::editor {
void EditorUi::update_large_document_pending_view_edit_profile(
    OpenDocument& opened, prototype::LargeDocumentSession& session,
    const prototype::SessionUpdate* update) {
  if (opened.profile_interaction_target == 0) return;
  const auto abort_profile = [this, &opened](const char* reason) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=pending-view-edit-aborted reason=%s\n",
                 reason);
    opened.profile_interaction_target = 0;
    opened.profile_interaction_action_active = false;
    plainroot_toolkit_application_quit(application_);
  };
  const auto validate_pending_input_guard = [this, &session](bool editable) {
    if (!session.viewport_pending() ||
        session.viewport_editable() != editable || text_area_ == nullptr)
      return false;

    const auto selection_before = session.selection();
    const std::string_view viewport_before(session.viewport_text());
    const auto first_line_before = session.first_line();
    const auto check_event = [this](std::uint32_t type, std::uint32_t key,
                                    std::uint8_t expected_handled) {
      plainroot_ui_event_v1 event{};
      event.struct_size = sizeof(event);
      event.type = type;
      event.key = key;
      std::uint8_t handled = PLAINROOT_UI_EVENT_UNHANDLED;
      return large_document_input(this, text_area_, &event, &handled) ==
                 PLAINROOT_UI_RESULT_OK &&
             handled == expected_handled;
    };
    const auto blocked =
        PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
    const auto blocked_key = editable ? PLAINROOT_UI_KEY_PAGE_DOWN
                                      : PLAINROOT_UI_KEY_DOWN;
    const bool key_guard_ok =
        check_event(PLAINROOT_UI_EVENT_KEY_DOWN, PLAINROOT_UI_KEY_TAB,
                    PLAINROOT_UI_EVENT_UNHANDLED) &&
        check_event(PLAINROOT_UI_EVENT_KEY_DOWN, blocked_key, blocked);
    const bool pointer_guard_ok =
        check_event(PLAINROOT_UI_EVENT_POINTER_DOWN, 0, blocked) &&
        check_event(PLAINROOT_UI_EVENT_POINTER_MOVE, 0, blocked) &&
        check_event(PLAINROOT_UI_EVENT_POINTER_UP, 0, blocked);
    std::uint8_t text_handled = PLAINROOT_UI_EVENT_UNHANDLED;
    const bool text_guard_ok =
        large_document_text_input(this, text_area_, "z", 1, &text_handled) ==
            PLAINROOT_UI_RESULT_OK &&
        text_handled == (editable ? PLAINROOT_UI_EVENT_UNHANDLED
                                  : PLAINROOT_UI_EVENT_HANDLED);
    std::uint8_t scroll_handled = PLAINROOT_UI_EVENT_UNHANDLED;
    const bool scroll_guard_ok =
        large_document_scroll(this, text_area_, 0.0F, 1.0F,
                              &scroll_handled) == PLAINROOT_UI_RESULT_OK &&
        scroll_handled == PLAINROOT_UI_EVENT_HANDLED;
    const auto selection_after = session.selection();
    const bool state_unchanged =
        session.viewport_pending() && session.viewport_editable() == editable &&
        !session.operation_pending() &&
        session.first_line() == first_line_before &&
        selection_after.anchor == selection_before.anchor &&
        selection_after.cursor == selection_before.cursor &&
        session.viewport_text() == viewport_before;
    return key_guard_ok && pointer_guard_ok && text_guard_ok &&
           scroll_guard_ok && state_unchanged;
  };

  if (!opened.profile_pending_view_edit_started) {
    const auto progress = session.progress();
    if (progress.failed) {
      abort_profile("document_index_failed");
      return;
    }
    if (progress.index_complete) {
      abort_profile("pending_append_not_observed");
      return;
    }
    static std::uint64_t noneditable_guard_document = 0;
    if (session.viewport_pending() && !session.viewport_editable() &&
        noneditable_guard_document != session.document_id()) {
      if (!validate_pending_input_guard(false)) {
        abort_profile("pending_noneditable_input_guard_failed");
        return;
      }
      noneditable_guard_document = session.document_id();
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=pending-view-input-guard result=pass "
                   "viewport_editable=0 key_tab=forward key_down=blocked "
                   "text=blocked pointer=blocked scroll=blocked\n");
    }
    if (session.first_line() == 1 && !session.viewport_pending() &&
        progress.oversized_line_count != 0 &&
        progress.known_line_starts >= 2) {
      if (session.navigate_to_line(2) !=
          prototype::RequestStatus::queued) {
        abort_profile("could_not_open_following_rows");
        return;
      }
      sync_large_document_text_area(false);
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=pending-view-edit-seek line=2 "
                   "bytes_scanned=%llu index_complete=0\n",
                   static_cast<unsigned long long>(progress.bytes_scanned));
      return;
    }
    if (!session.viewport_ready() || !session.viewport_pending() ||
        !session.viewport_editable())
      return;

    const std::string& viewport = session.viewport_text();
    const auto requested_row =
        prototype::large_document_profile_pending_view_edit_row();
    if (requested_row == 0) {
      abort_profile("invalid_visible_row");
      return;
    }
    std::size_t editable_offset = std::string::npos;
    std::uint32_t editable_row = 0;
    std::size_t line_start = 0;
    while (line_start < viewport.size()) {
      const auto newline = viewport.find('\n', line_start);
      const auto line_end = newline == std::string::npos
                                ? viewport.size()
                                : newline;
      const std::string_view line(viewport.data() + line_start,
                                  line_end - line_start);
      if (!line.empty() && line != "\xe2\x80\xa6") {
        ++editable_row;
        if (editable_row == requested_row) {
          editable_offset = line_start;
          break;
        }
      }
      if (newline == std::string::npos) break;
      line_start = newline + 1;
    }
    if (editable_offset == std::string::npos) return;

    const auto edit_bytes = prototype::large_document_profile_edit_bytes();
    if (edit_bytes == 0) {
      abort_profile("invalid_edit_bytes");
      return;
    }
    try {
      opened.profile_interaction_insert_text.assign(edit_bytes, 'x');
      const auto selected_line_end = viewport.find('\n', editable_offset);
      const auto selected_line_size =
          (selected_line_end == std::string::npos ? viewport.size()
                                                  : selected_line_end) -
          editable_offset;
      opened.profile_interaction_expected_view.assign(
          viewport.data(), editable_offset);
      opened.profile_interaction_expected_view.insert(
          opened.profile_interaction_expected_view.size(),
          opened.profile_interaction_insert_text);
      opened.profile_interaction_expected_view.append(
          viewport.data() + editable_offset, selected_line_size);
    } catch (...) {
      abort_profile("profile_storage_allocation_failed");
      return;
    }

    session.set_selection({editable_offset, editable_offset});
    sync_large_document_text_area(false);
    if (!validate_pending_input_guard(true)) {
      abort_profile("pending_view_input_guard_failed");
      return;
    }
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=pending-view-input-guard result=pass "
                 "viewport_editable=1 key_tab=forward key_page_down=blocked "
                 "text=allowed pointer=blocked scroll=blocked\n");

    (void)plainroot_ui_widget_accessibility_perform_action_v1(
        text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
    opened.profile_pending_view_edit_started = true;
    opened.profile_interaction_action_active = true;
    opened.profile_interaction_view_ready = false;
    opened.profile_interaction_operation_ready = false;
    opened.profile_interaction_started_at =
        prototype::LargeDocumentProfileClock::now();

    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=pending-view-edit-start line=%llu visible_row=%u "
                 "source_bytes=%llu bytes_scanned=%llu index_complete=%u "
                 "viewport_pending=1 viewport_editable=1 edit_bytes=%zu\n",
                 static_cast<unsigned long long>(session.first_line()),
                 requested_row,
                 static_cast<unsigned long long>(progress.source_size_bytes),
                 static_cast<unsigned long long>(progress.bytes_scanned),
                 progress.index_complete ? 1U : 0U,
                 opened.profile_interaction_insert_text.size());
    const auto result = plainroot_ui_context_insert_text_v1(
        context_, opened.profile_interaction_insert_text.data(),
        static_cast<std::uint32_t>(
            opened.profile_interaction_insert_text.size()));
    if (result != PLAINROOT_UI_RESULT_OK || !session.operation_pending()) {
      abort_profile("edit_input_rejected");
      return;
    }
    return;
  }

  if (!opened.profile_interaction_action_active || update == nullptr) return;
  if (update->source_failed || update->viewport_failed ||
      (update->operation_finished &&
       update->operation == prototype::CompletionKind::edit &&
       !update->operation_succeeded)) {
    abort_profile("operation_failed");
    return;
  }

  if (update->viewport_changed) opened.profile_interaction_view_ready = true;
  if (update->operation_finished &&
      update->operation == prototype::CompletionKind::edit)
    opened.profile_interaction_operation_ready = true;
  if (!opened.profile_interaction_view_ready ||
      !opened.profile_interaction_operation_ready ||
      !opened.profile_interaction_started_at)
    return;

  const std::string& viewport = session.viewport_text();
  if (viewport.size() < opened.profile_interaction_expected_view.size() ||
      viewport.compare(0, opened.profile_interaction_expected_view.size(),
                       opened.profile_interaction_expected_view) != 0) {
    abort_profile("updated_viewport_mismatch");
    return;
  }

  const auto elapsed = std::chrono::duration<double, std::milli>(
      prototype::LargeDocumentProfileClock::now() -
      *opened.profile_interaction_started_at);
  const auto progress = session.progress();
  std::fprintf(stderr,
               "plainroot-editor-large-profile "
               "op=pending-view-edit-result success=1 viewport_match=1 "
               "elapsed_ms=%.3f index_complete=%u bytes_scanned=%llu\n",
               elapsed.count(), progress.index_complete ? 1U : 0U,
               static_cast<unsigned long long>(progress.bytes_scanned));
  opened.profile_interaction_target = 0;
  opened.profile_interaction_action_active = false;
  plainroot_toolkit_application_quit(application_);
}

}  // namespace plainroot::editor
