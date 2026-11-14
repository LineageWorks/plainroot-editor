#include "editor_ui.hpp"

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
    set_status(_("Loading long-line position…"));
    sync_large_document_text_area(false);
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
    set_status(_("Loading long-line position…"));
    sync_large_document_text_area(false);
  } else {
    sync_large_document_text_area(false);
    update_status_position();
  }
}

}  // namespace plainroot::editor
