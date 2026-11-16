#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/widgets.h>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

void sync_selection_from_widget(prototype::LargeDocumentSession *session,
                                plainroot_ui_widget *widget) {
  if (session == nullptr || widget == nullptr) return;
  std::size_t anchor = 0;
  std::size_t cursor = 0;
  std::uint32_t anchor_affinity = prototype::kCaretAffinityLeading;
  std::uint32_t cursor_affinity = prototype::kCaretAffinityLeading;
  if (plainroot_ui_text_area_get_selection_v2(
          widget, &anchor, &cursor, &anchor_affinity, &cursor_affinity) ==
      PLAINROOT_UI_RESULT_OK)
    session->set_selection({anchor, cursor}, anchor_affinity, cursor_affinity);
}

bool extend_pointer_selection(plainroot_ui_widget *widget,
                              prototype::LargeDocumentSession *session,
                              const plainroot_ui_event_v1 *event,
                              bool right_to_left) {
  if (widget == nullptr || session == nullptr || event == nullptr) return false;
  plainroot_ui_rect_v1 bounds{};
  bounds.struct_size = sizeof(bounds);
  if (plainroot_ui_widget_bounds_v1(widget, &bounds) != PLAINROOT_UI_RESULT_OK)
    return false;

  std::int64_t line_delta = 0;
  if (event->y < bounds.y)
    line_delta = -1;
  else if (event->y > bounds.y + bounds.height)
    line_delta = 1;
  if (line_delta != 0) {
    if (session->viewport_pending()) return true;
    sync_selection_from_widget(session, widget);
    return session->extend_selection_lines(line_delta) ==
           prototype::RequestStatus::queued;
  }

  std::size_t anchor = 0;
  std::size_t cursor = 0;
  std::uint32_t anchor_affinity = prototype::kCaretAffinityLeading;
  std::uint32_t cursor_affinity = prototype::kCaretAffinityLeading;
  if (plainroot_ui_text_area_get_selection_v2(
          widget, &anchor, &cursor, &anchor_affinity, &cursor_affinity) !=
      PLAINROOT_UI_RESULT_OK)
    return false;
  const bool rtl = session->paragraph_is_rtl_at(cursor, right_to_left);
  int window_direction = 0;
  if (event->x < bounds.x)
    window_direction = rtl ? 1 : -1;
  else if (event->x > bounds.x + bounds.width)
    window_direction = rtl ? -1 : 1;
  if (window_direction == 0) return false;
  if (session->viewport_pending()) return true;
  session->set_selection({anchor, cursor}, anchor_affinity, cursor_affinity);
  return session->navigate_line_window_edge(window_direction, true) ==
         prototype::RequestStatus::queued;
}

}  // namespace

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
  auto *opened = self->active_open_document_;
  if (opened != nullptr &&
      opened->profile_line_window_phase ==
          LargeLineWindowProfilePhase::waiting_for_pointer_caret &&
      prototype::
          large_document_profile_line_windows_compositor_pointer_input()) {
    if (event->type == PLAINROOT_UI_EVENT_POINTER_DOWN &&
        !opened->profile_line_window_pointer_caret_dispatched) {
      opened->profile_line_window_pointer_caret_external_down = true;
      opened->profile_line_window_action_started_at =
          prototype::LargeDocumentProfileClock::now();
      opened->profile_line_window_action_started_monotonic_ns =
          prototype::large_document_profile_monotonic_ns();
      opened->profile_line_window_presentation_baseline =
          opened->profile_line_window_require_presentations &&
                  self->window_ != nullptr
              ? plainroot_toolkit_window_last_frame_sequence_v1(self->window_)
              : 0;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-pointer-caret "
                   "compositor-pointer-down x=%.2f y=%.2f\n",
                   event->x, event->y);
    } else if (event->type == PLAINROOT_UI_EVENT_POINTER_UP &&
               opened->profile_line_window_pointer_caret_external_down) {
      opened->profile_line_window_pointer_caret_external_down = false;
      opened->profile_line_window_pointer_caret_dispatched = true;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-pointer-caret "
                   "compositor-pointer-up x=%.2f y=%.2f\n",
                   event->x, event->y);
    }
  }
  if (opened != nullptr &&
      opened->profile_line_window_phase ==
          LargeLineWindowProfilePhase::waiting_for_pointer_drag) {
    if (event->type == PLAINROOT_UI_EVENT_POINTER_DOWN &&
        !opened->profile_line_window_pointer_drag_external_down &&
        !opened->profile_line_window_pointer_drag_dispatched) {
      opened->profile_line_window_pointer_drag_external_down = true;
      opened->profile_line_window_action_started_at =
          prototype::LargeDocumentProfileClock::now();
      opened->profile_line_window_action_started_monotonic_ns =
          prototype::large_document_profile_monotonic_ns();
      opened->profile_line_window_presentation_baseline =
          opened->profile_line_window_require_presentations &&
                  self->window_ != nullptr
              ? plainroot_toolkit_window_last_frame_sequence_v1(self->window_)
              : 0;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-pointer-drag compositor-pointer-down "
                   "x=%.2f y=%.2f\n",
                   event->x, event->y);
    } else if (event->type == PLAINROOT_UI_EVENT_POINTER_UP &&
               opened->profile_line_window_pointer_drag_external_down) {
      opened->profile_line_window_pointer_drag_external_down = false;
      opened->profile_line_window_pointer_drag_dispatched = true;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-pointer-drag compositor-pointer-up "
                   "x=%.2f y=%.2f\n",
                   event->x, event->y);
    }
  }
  if (opened != nullptr &&
      opened->profile_line_window_compositor_key_input &&
      opened->profile_line_window_phase ==
          LargeLineWindowProfilePhase::waiting_for_compositor_key &&
      event->type == PLAINROOT_UI_EVENT_KEY_DOWN) {
    if (event->key != opened->profile_line_window_compositor_key ||
        event->modifiers != 0) {
      *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-compositor-key-ignored "
                   "key=%u expected_key=%u modifiers=%u\n",
                   event->key, opened->profile_line_window_compositor_key,
                   event->modifiers);
      return PLAINROOT_UI_RESULT_OK;
    }
    opened->profile_line_window_action_started_at =
        prototype::LargeDocumentProfileClock::now();
    opened->profile_line_window_action_started_monotonic_ns =
        prototype::large_document_profile_monotonic_ns();
    opened->profile_line_window_presentation_baseline =
        opened->profile_line_window_require_presentations &&
                self->window_ != nullptr
            ? plainroot_toolkit_window_last_frame_sequence_v1(self->window_)
            : 0;
    opened->profile_line_window_phase =
        LargeLineWindowProfilePhase::waiting_for_next_window;
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-compositor-key-received "
                 "key=%u action_started_ns=%llu "
                 "baseline_frame_sequence=%llu\n",
                 event->key,
                 static_cast<unsigned long long>(
                     opened->profile_line_window_action_started_monotonic_ns),
                 static_cast<unsigned long long>(
                     opened->profile_line_window_presentation_baseline));
  }
  if (self->active_open_document_ != nullptr &&
      self->active_open_document_->pending_large_clipboard_fd >= 0) {
    if (event->type == PLAINROOT_UI_EVENT_KEY_DOWN &&
        event->key == PLAINROOT_UI_KEY_ESCAPE) {
      *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT;
      self->cancel_large_document_clipboard();
    } else if (!(event->key == PLAINROOT_UI_KEY_TAB &&
                 ((event->modifiers & PLAINROOT_UI_MODIFIER_SHIFT) != 0 ||
                  (event->modifiers & PLAINROOT_UI_MODIFIER_CONTROL) != 0))) {
      *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
    }
    return PLAINROOT_UI_RESULT_OK;
  }
  if (session->viewport_pending()) {
    if (event->type == PLAINROOT_UI_EVENT_KEY_DOWN &&
        event->key == PLAINROOT_UI_KEY_TAB)
      return PLAINROOT_UI_RESULT_OK;
    if (event->type == PLAINROOT_UI_EVENT_KEY_DOWN &&
        session->viewport_editable()) {
      if (event->key == PLAINROOT_UI_KEY_PAGE_UP ||
          event->key == PLAINROOT_UI_KEY_PAGE_DOWN) {
        *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
        return PLAINROOT_UI_RESULT_OK;
      }
    } else {
      if (event->type == PLAINROOT_UI_EVENT_KEY_DOWN ||
          event->type == PLAINROOT_UI_EVENT_POINTER_DOWN ||
          event->type == PLAINROOT_UI_EVENT_POINTER_MOVE ||
          event->type == PLAINROOT_UI_EVENT_POINTER_UP)
        *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
      return PLAINROOT_UI_RESULT_OK;
    }
  }
  const auto return_to_widget = [self]() {
    self->schedule_large_document_selection_sync();
    return PLAINROOT_UI_RESULT_OK;
  };
  if (event->type == PLAINROOT_UI_EVENT_POINTER_DOWN) {
    session->clear_document_selection();
    // The text-area default handler places the caret on pointer-down. Defer
    // syncing that transient selection until pointer-move or pointer-up so a
    // long-line drag can request its next viewport before queuing a stale
    // intermediate frame.
    *handled = PLAINROOT_UI_EVENT_UNHANDLED_NO_REDRAW;
    return PLAINROOT_UI_RESULT_OK;
  }
  if (event->type == PLAINROOT_UI_EVENT_POINTER_MOVE) {
    if (extend_pointer_selection(widget, session, event,
                                  self->text_direction_ ==
                                      PLAINROOT_UI_TEXT_RTL)) {
      if (opened != nullptr &&
          opened->profile_line_window_phase ==
              LargeLineWindowProfilePhase::waiting_for_pointer_drag &&
          opened->profile_line_window_pointer_drag_external_down &&
          !opened->profile_line_window_pointer_drag_anchor_captured) {
        prototype::DocumentSelection selection{};
        if (session->document_selection(&selection)) {
          opened->profile_line_window_pointer_drag_anchor = selection.anchor;
          opened->profile_line_window_pointer_drag_anchor_captured = true;
          std::fprintf(stderr,
                       "plainroot-editor-large-profile "
                       "op=line-window-pointer-drag "
                       "selection-anchor=%llu\n",
                       static_cast<unsigned long long>(selection.anchor));
        }
      }
      *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
    } else {
      return return_to_widget();
    }
    return PLAINROOT_UI_RESULT_OK;
  }
  if (event->type == PLAINROOT_UI_EVENT_POINTER_UP) {
    if (!session->viewport_pending())
      sync_selection_from_widget(session, widget);
    return return_to_widget();
  }
  if (event->type != PLAINROOT_UI_EVENT_KEY_DOWN)
    return PLAINROOT_UI_RESULT_OK;
  if (opened != nullptr)
    opened->pending_large_document_paste =
        event->key == PLAINROOT_UI_KEY_PASTE;
  std::size_t anchor = 0;
  std::size_t cursor = 0;
  std::uint32_t anchor_affinity = prototype::kCaretAffinityLeading;
  std::uint32_t cursor_affinity = prototype::kCaretAffinityLeading;
  if (plainroot_ui_text_area_get_selection_v2(
          widget, &anchor, &cursor, &anchor_affinity, &cursor_affinity) ==
      PLAINROOT_UI_RESULT_OK)
    session->set_selection({anchor, cursor}, anchor_affinity, cursor_affinity);

  const bool selection_is_offscreen =
      session->selection_extends_past_viewport() ||
      session->document_selection_is_all();
  if ((event->key == PLAINROOT_UI_KEY_HOME ||
       event->key == PLAINROOT_UI_KEY_END) &&
      session->line_window_active_at(cursor)) {
    const auto result = session->navigate_line_window_boundary(
        cursor, event->key == PLAINROOT_UI_KEY_END,
        (event->modifiers & PLAINROOT_UI_MODIFIER_SHIFT) != 0);
    if (result == prototype::RequestStatus::queued) {
      *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
      return PLAINROOT_UI_RESULT_OK;
    }
    if (event->key == PLAINROOT_UI_KEY_END &&
        result == prototype::RequestStatus::index_pending) {
      *handled = 1;
      self->set_status(_("Wait for indexing to finish before moving to the end "
                         "of this long line."));
      return PLAINROOT_UI_RESULT_OK;
    }
  }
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
    const bool right = event->key == PLAINROOT_UI_KEY_RIGHT;
    if (session->navigate_line_window_horizontal(
            cursor, right,
            self->text_direction_ == PLAINROOT_UI_TEXT_RTL, true) ==
        prototype::RequestStatus::queued) {
      *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
      return PLAINROOT_UI_RESULT_OK;
    }
    return return_to_widget();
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
    *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
    return PLAINROOT_UI_RESULT_OK;
  }
  if ((event->modifiers & PLAINROOT_UI_MODIFIER_SHIFT) != 0)
    return return_to_widget();
  int window_direction = 2;
  if (event->key == PLAINROOT_UI_KEY_LEFT ||
      event->key == PLAINROOT_UI_KEY_RIGHT) {
    const bool right = event->key == PLAINROOT_UI_KEY_RIGHT;
    const auto window_result = session->navigate_line_window_horizontal(
        cursor, right, self->text_direction_ == PLAINROOT_UI_TEXT_RTL);
    if (window_result == prototype::RequestStatus::queued) {
      *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
      return PLAINROOT_UI_RESULT_OK;
    }
  } else if (event->key == PLAINROOT_UI_KEY_ENTER) {
    window_direction = 0;
  }
  if (window_direction != 2) {
    const auto window_result =
        session->navigate_line_window(cursor, window_direction);
    if (window_result == prototype::RequestStatus::queued) {
      *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
      return PLAINROOT_UI_RESULT_OK;
    }
  }
  std::int64_t delta = 0;
  if (event->key == PLAINROOT_UI_KEY_PAGE_UP)
    delta = -48;
  else if (event->key == PLAINROOT_UI_KEY_PAGE_DOWN)
    delta = 48;
  else
    return return_to_widget();
  const std::uint64_t previous_first_line = session->first_line();
  const auto result = session->navigate_lines(delta);
  if (result == prototype::RequestStatus::queued) {
    *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
    if (session->first_line() != previous_first_line &&
        prototype::large_document_profile_enabled()) {
      self->active_open_document_->profile_navigation_started_at =
          prototype::LargeDocumentProfileClock::now();
      self->active_open_document_->profile_navigation_target_line =
          session->first_line();
    }
  }
  return result == prototype::RequestStatus::queued
             ? PLAINROOT_UI_RESULT_OK
             : return_to_widget();
}

}  // namespace plainroot::editor
