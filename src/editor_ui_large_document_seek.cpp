#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/widgets.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <new>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

double slider_position(std::uint64_t offset, std::uint64_t length) {
  if (length <= 1) return 0.0;
  const auto bounded = std::min(offset, length - 1);
  return static_cast<double>(static_cast<long double>(bounded) /
                             static_cast<long double>(length - 1));
}

std::uint64_t offset_for_slider(double position, std::uint64_t length) {
  if (length <= 1) return 0;
  const std::uint64_t maximum_offset = length - 1;
  const long double bounded = std::clamp(
      static_cast<long double>(position), 0.0L, 1.0L);
  const long double scaled =
      bounded * static_cast<long double>(maximum_offset);
  const long double maximum = static_cast<long double>(maximum_offset);
  if (scaled >= maximum) return maximum_offset;
  if (scaled <= 0.0L) return 0;
  const long double rounded = std::floor(scaled + 0.5L);
  if (rounded >= maximum) return maximum_offset;
  return static_cast<std::uint64_t>(rounded);
}

}  // namespace

void EditorUi::large_document_line_seek_changed(
    void *user_data, plainroot_ui_widget *widget) {
  auto *self = static_cast<EditorUi *>(user_data);
  if (self == nullptr || widget != self->large_document_line_seek_slider_ ||
      self->syncing_large_document_line_seek_slider_)
    return;
  double position = 0.0;
  if (plainroot_ui_slider_get_value_v1(widget, &position) ==
      PLAINROOT_UI_RESULT_OK)
    self->request_large_document_line_seek(position);
}

plainroot_ui_result_v1 EditorUi::large_document_line_seek_input(
    void *user_data, plainroot_ui_widget *widget,
    const plainroot_ui_event_v1 *event, uint8_t *handled) {
  auto *self = static_cast<EditorUi *>(user_data);
  if (handled != nullptr) *handled = PLAINROOT_UI_EVENT_UNHANDLED;
  if (self == nullptr || widget != self->large_document_line_seek_slider_ ||
      event == nullptr || handled == nullptr)
    return PLAINROOT_UI_RESULT_OK;

  if (event->type == PLAINROOT_UI_EVENT_FOCUS_LOST) {
    self->large_document_line_seek_pointer_dragging_ = false;
    return PLAINROOT_UI_RESULT_OK;
  }

  auto *session = self->active_large_document();
  auto *opened = self->active_open_document_;
  if (session == nullptr || opened == nullptr) {
    self->large_document_line_seek_pointer_dragging_ = false;
    return PLAINROOT_UI_RESULT_OK;
  }

  if (opened->profile_line_window_phase ==
          LargeLineWindowProfilePhase::waiting_for_slider_pointer &&
      prototype::
          large_document_profile_line_windows_seek_compositor_input()) {
    if (event->type == PLAINROOT_UI_EVENT_POINTER_DOWN &&
        !opened->profile_line_window_slider_pointer_down) {
      opened->profile_line_window_slider_pointer_down = true;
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
                   "op=line-window-slider-profile "
                   "compositor-pointer-down x=%.2f y=%.2f\n",
                   event->x, event->y);
    } else if (event->type == PLAINROOT_UI_EVENT_POINTER_UP &&
               opened->profile_line_window_slider_pointer_down) {
      opened->profile_line_window_slider_pointer_up = true;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=line-window-slider-profile "
                   "compositor-pointer-up x=%.2f y=%.2f\n",
                   event->x, event->y);
    }
  }

  const bool seek_in_flight =
      session->viewport_pending() && opened->large_document_line_seek_in_flight;
  if (session->operation_pending() || session->save_pending() ||
      session->search_pending() || session->stream_pending() ||
      opened->pending_large_clipboard_fd >= 0 ||
      (session->viewport_pending() && !seek_in_flight)) {
    self->large_document_line_seek_pointer_dragging_ = false;
    return PLAINROOT_UI_RESULT_OK;
  }

  double next_position = 0.0;
  bool update_position = false;
  switch (event->type) {
    case PLAINROOT_UI_EVENT_POINTER_DOWN:
      self->large_document_line_seek_pointer_dragging_ = true;
      update_position = true;
      break;
    case PLAINROOT_UI_EVENT_POINTER_MOVE:
      update_position = self->large_document_line_seek_pointer_dragging_;
      break;
    case PLAINROOT_UI_EVENT_POINTER_UP:
      update_position = self->large_document_line_seek_pointer_dragging_;
      self->large_document_line_seek_pointer_dragging_ = false;
      break;
    case PLAINROOT_UI_EVENT_KEY_DOWN:
      if (event->key != PLAINROOT_UI_KEY_UP &&
          event->key != PLAINROOT_UI_KEY_RIGHT &&
          event->key != PLAINROOT_UI_KEY_DOWN &&
          event->key != PLAINROOT_UI_KEY_LEFT)
        return PLAINROOT_UI_RESULT_OK;
      if (plainroot_ui_slider_get_value_v1(widget, &next_position) !=
          PLAINROOT_UI_RESULT_OK)
        return PLAINROOT_UI_RESULT_OK;
      // Match the toolkit's default keyboard step for a continuous slider.
      next_position += event->key == PLAINROOT_UI_KEY_UP ||
                               event->key == PLAINROOT_UI_KEY_RIGHT
                           ? 0.01
                           : -0.01;
      next_position = std::clamp(next_position, 0.0, 1.0);
      update_position = true;
      break;
    default:
      return PLAINROOT_UI_RESULT_OK;
  }

  if (!update_position) return PLAINROOT_UI_RESULT_OK;
  if (event->type == PLAINROOT_UI_EVENT_POINTER_DOWN ||
      event->type == PLAINROOT_UI_EVENT_POINTER_MOVE ||
      event->type == PLAINROOT_UI_EVENT_POINTER_UP) {
    if (!std::isfinite(event->x)) return PLAINROOT_UI_RESULT_OK;
    plainroot_ui_rect_v1 bounds{};
    bounds.struct_size = sizeof(bounds);
    if (plainroot_ui_widget_bounds_v1(widget, &bounds) !=
        PLAINROOT_UI_RESULT_OK)
      return PLAINROOT_UI_RESULT_OK;
    next_position = std::clamp(
        (static_cast<double>(event->x) - bounds.x - 7.0) /
            std::max(1.0, static_cast<double>(bounds.width) - 14.0),
        0.0, 1.0);
  }

  const auto result = plainroot_ui_slider_set_value_v1(widget, next_position);
  if (result != PLAINROOT_UI_RESULT_OK) return result;

  const bool defer_refresh =
      session->viewport_pending() &&
      opened->large_document_line_seek_in_flight;
  *handled = defer_refresh
                 ? PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW
                 : PLAINROOT_UI_EVENT_HANDLED;
  return PLAINROOT_UI_RESULT_OK;
}

void EditorUi::dispatch_large_document_selection_sync(void *user_data) {
  auto *pending =
      static_cast<std::weak_ptr<LargeDocumentSelectionSyncLifetime> *>(
          user_data);
  if (pending == nullptr) return;
  const auto lifetime = pending->lock();
  if (lifetime == nullptr) return;
  lifetime->posted = false;
  if (lifetime->owner != nullptr)
    lifetime->owner->sync_large_document_selection_from_widget();
}

void EditorUi::destroy_large_document_selection_sync(void *user_data) {
  delete static_cast<std::weak_ptr<LargeDocumentSelectionSyncLifetime> *>(
      user_data);
}

void EditorUi::schedule_large_document_selection_sync() {
  if (application_ == nullptr ||
      large_document_selection_sync_lifetime_ == nullptr ||
      large_document_selection_sync_lifetime_->posted)
    return;
  auto *pending = new (std::nothrow)
      std::weak_ptr<LargeDocumentSelectionSyncLifetime>(
          large_document_selection_sync_lifetime_);
  if (pending == nullptr) return;
  large_document_selection_sync_lifetime_->posted = true;
  if (plainroot_toolkit_application_post_v1(
          application_, dispatch_large_document_selection_sync, pending,
          destroy_large_document_selection_sync) != PLAINROOT_TOOLKIT_RESULT_OK) {
    large_document_selection_sync_lifetime_->posted = false;
    delete pending;
  }
}

void EditorUi::sync_large_document_selection_from_widget() {
  auto *session = active_large_document();
  if (session == nullptr || text_area_ == nullptr) {
    sync_large_document_line_seek();
    return;
  }
  // A pending line-window read will replace the text area and seek control
  // together when its viewport arrives. Updating the slider from the old
  // viewport here would schedule an intermediate stale frame.
  if (session->viewport_pending()) return;
  if (!session->operation_pending()) {
    std::size_t anchor = 0;
    std::size_t cursor = 0;
    std::uint32_t anchor_affinity = prototype::kCaretAffinityLeading;
    std::uint32_t cursor_affinity = prototype::kCaretAffinityLeading;
    if (plainroot_ui_text_area_get_selection_v2(
            text_area_, &anchor, &cursor, &anchor_affinity,
            &cursor_affinity) == PLAINROOT_UI_RESULT_OK)
      session->set_selection({anchor, cursor}, anchor_affinity,
                             cursor_affinity);
  }
  sync_large_document_line_seek();
  auto *opened = active_open_document_;
  if (opened != nullptr &&
      opened->profile_line_window_phase ==
          LargeLineWindowProfilePhase::waiting_for_pointer_caret &&
      opened->profile_line_window_pointer_caret_dispatched &&
      prototype::
          large_document_profile_line_windows_compositor_pointer_input()) {
    update_large_document_pointer_caret_profile(*opened, *session);
  }
}

void EditorUi::sync_large_document_line_seek() {
  if (large_document_line_seek_slider_ == nullptr) return;
  auto *session = active_large_document();
  auto *opened = active_open_document_;
  prototype::LineWindowSeekInfo info;
  if (session == nullptr || opened == nullptr ||
      !session->line_window_seek_info(&info)) {
    (void)plainroot_ui_widget_set_visible_v1(
        large_document_line_seek_slider_, 0);
    (void)plainroot_ui_widget_set_enabled_v1(
        large_document_line_seek_slider_, 0);
    return;
  }

  (void)plainroot_ui_widget_set_visible_v1(
      large_document_line_seek_slider_, 1);
  syncing_large_document_line_seek_slider_ = true;
  (void)plainroot_ui_slider_set_value_v1(
      large_document_line_seek_slider_,
      slider_position(info.cursor_offset, info.byte_length));
  syncing_large_document_line_seek_slider_ = false;

  const bool enabled =
      !session->operation_pending() && !session->save_pending() &&
      !session->search_pending() &&
      (!session->viewport_pending() ||
       opened->large_document_line_seek_in_flight);
  (void)plainroot_ui_widget_set_enabled_v1(
      large_document_line_seek_slider_, enabled ? 1U : 0U);
}

void EditorUi::request_large_document_line_seek(double position) {
  auto *session = active_large_document();
  auto *opened = active_open_document_;
  if (session == nullptr || opened == nullptr) return;
  prototype::LineWindowSeekInfo info;
  if (!session->line_window_seek_info(&info) || info.byte_length == 0) {
    sync_large_document_line_seek();
    return;
  }
  const std::uint64_t offset = offset_for_slider(position, info.byte_length);

  if (session->viewport_pending() &&
      opened->large_document_line_seek_in_flight) {
    opened->pending_large_document_line_seek = true;
    opened->pending_large_document_line_seek_line = info.line_number;
    opened->pending_large_document_line_seek_offset = offset;
    return;
  }
  if (session->viewport_pending() || session->operation_pending() ||
      session->save_pending() || session->search_pending()) {
    sync_large_document_line_seek();
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }

  const auto result = session->seek_line_window(info.line_number, offset);
  if (result != prototype::RequestStatus::queued) {
    sync_large_document_line_seek();
    set_status(result == prototype::RequestStatus::index_pending
                   ? _("Wait for indexing to finish before seeking in this long line.")
                   : _("Unable to move to the requested long-line position."));
    return;
  }
  opened->large_document_line_seek_in_flight = session->viewport_pending();
  if (opened->large_document_line_seek_in_flight) {
    // Let the current frame remain visible until the requested viewport is
    // ready. A loading-status redraw here can present the old text first and
    // require a second frame for the new viewport.
    if (text_area_ != nullptr)
      (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
  } else {
    sync_large_document_text_area(false);
    update_status_position();
  }
}

void EditorUi::flush_large_document_line_seek(OpenDocument &opened) {
  if (!opened.pending_large_document_line_seek ||
      opened.large_document_line_seek_in_flight ||
      &opened != active_open_document_ || opened.large_document == nullptr)
    return;
  auto &session = *opened.large_document;
  if (session.viewport_pending() || session.operation_pending() ||
      session.save_pending() || session.search_pending())
    return;

  const std::uint64_t line = opened.pending_large_document_line_seek_line;
  const std::uint64_t offset = opened.pending_large_document_line_seek_offset;
  opened.pending_large_document_line_seek = false;
  opened.pending_large_document_line_seek_line = 0;
  opened.pending_large_document_line_seek_offset = 0;
  const auto result = session.seek_line_window(line, offset);
  if (result != prototype::RequestStatus::queued) {
    sync_large_document_line_seek();
    set_status(_("Unable to move to the requested long-line position."));
    return;
  }
  opened.large_document_line_seek_in_flight = session.viewport_pending();
  if (opened.large_document_line_seek_in_flight) {
    if (text_area_ != nullptr)
      (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
  } else {
    sync_large_document_text_area(false);
    update_status_position();
  }
}

}  // namespace plainroot::editor
