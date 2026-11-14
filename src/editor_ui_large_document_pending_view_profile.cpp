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
