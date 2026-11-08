#include "editor_ui.hpp"
#include "editor_ui_paths.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/widgets.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string_view>
#include <utility>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

std::uint32_t length(std::string_view text) {
  return static_cast<std::uint32_t>(text.size());
}

std::string normalized_path(const std::string& path) {
  const auto absolute = detail::absolute_path(path);
  return absolute.has_value() ? *absolute : path;
}

bool append_child(plainroot_ui_widget* parent, plainroot_ui_widget* child) {
  return parent != nullptr && child != nullptr &&
         plainroot_ui_widget_add_child_v1(parent, child) ==
             PLAINROOT_UI_RESULT_OK;
}

}  // namespace

EditorUi::OpenDocument* EditorUi::find_open_document(std::uint64_t id) const {
  const auto found = std::find_if(
      open_documents_.begin(), open_documents_.end(),
      [id](const auto& document) { return document->id == id; });
  return found == open_documents_.end() ? nullptr : found->get();
}

EditorUi::OpenDocument* EditorUi::find_open_document_by_path(
    const std::string& path) const {
  const std::string normalized = normalized_path(path);
  const auto found = std::find_if(
      open_documents_.begin(), open_documents_.end(),
      [&normalized](const auto& document) {
        return document->document.has_path() &&
               normalized_path(document->document.path()) == normalized;
      });
  return found == open_documents_.end() ? nullptr : found->get();
}

EditorUi::OpenDocument* EditorUi::find_open_document_by_draft(
    const std::string& id) const {
  const auto found = std::find_if(
      open_documents_.begin(), open_documents_.end(),
      [&id](const auto& document) { return document->draft_id == id; });
  return found == open_documents_.end() ? nullptr : found->get();
}

bool EditorUi::activate_open_document(std::uint64_t id) {
  auto* next = find_open_document(id);
  if (next == nullptr) return false;
  if (next == active_open_document_) return true;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (const auto *large = active_large_document();
      large != nullptr &&
      (large->operation_pending() || large->save_pending())) {
    set_status(_("Please wait for the current file operation to finish."));
    return false;
  }
#endif

  if (document_ != nullptr && !document_->has_path() &&
      active_open_document_ != nullptr &&
      !active_open_document_->draft_id.empty() &&
      !checkpoint_active_draft(true))
    return false;

  stop_file_watch();
  active_open_document_ = next;
  document_ = &next->document;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (next->large_document != nullptr)
    start_file_watch(next->large_document->source_path());
  else
    start_file_watch(document_->path());
#else
  start_file_watch(document_->path());
#endif
  sync_text_area();
  if (text_area_ != nullptr)
    (void)plainroot_ui_widget_accessibility_perform_action_v1(
        text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
  return true;
}

bool EditorUi::create_open_document() {
  if (document_ != nullptr && !document_->has_path() &&
      active_open_document_ != nullptr &&
      !active_open_document_->draft_id.empty() &&
      !checkpoint_active_draft(true))
    return false;
  try {
    auto next = std::make_unique<OpenDocument>();
    next->id = next_open_document_id_++;
    auto* state = next.get();
    open_documents_.push_back(std::move(next));
    stop_file_watch();
    active_open_document_ = state;
    document_ = &state->document;
    start_file_watch({});
    sync_text_area();
    refresh_open_documents();
    if (text_area_ != nullptr)
      (void)plainroot_ui_widget_accessibility_perform_action_v1(
          text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
    return true;
  } catch (...) {
    set_status(_("Unable to create a new document."));
    return false;
  }
}

void EditorUi::request_close_open_document(std::uint64_t id) {
  if (open_pending_) {
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
  auto* state = find_open_document(id);
  if (state == nullptr) return;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (state->large_document != nullptr &&
      (state->large_document->operation_pending() ||
       state->large_document->save_pending())) {
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
#endif
  if (state != active_open_document_ && !activate_open_document(id)) return;
  if (document_ == nullptr || active_open_document_ == nullptr) return;

  if (!document_->has_path() && !current_document_has_content()) {
    discard_active_draft();
    close_open_document(id);
    return;
  }
  if (current_document_dirty() || !document_->has_path()) {
    deferred_open_document_id_ = id;
    begin_deferred_action(FileAction::close_open_document);
    return;
  }
  close_open_document(id);
}

void EditorUi::close_open_document(std::uint64_t id) {
  auto found = std::find_if(
      open_documents_.begin(), open_documents_.end(),
      [id](const auto& document) { return document->id == id; });
  if (found == open_documents_.end()) return;
  bool was_active = found->get() == active_open_document_;
  const std::size_t index = static_cast<std::size_t>(
      found - open_documents_.begin());
  if (was_active) {
    stop_file_watch();
    active_open_document_ = nullptr;
    document_ = nullptr;
  }
  open_documents_.erase(found);

  if (was_active) {
    if (open_documents_.empty()) {
      sync_text_area();
    } else {
      const auto next_index = std::min(index, open_documents_.size() - 1);
      (void)activate_open_document(open_documents_[next_index]->id);
    }
  } else {
    refresh_open_documents();
  }
  persist_session_state();
  update_sidebar_selection();
  set_status(_("Document closed."));
}

void EditorUi::clear_open_document_items() {
  open_document_select_ids_.clear();
  open_document_close_ids_.clear();
  for (auto* item : open_document_items_) {
    if (item == nullptr) continue;
    if (open_documents_list_ != nullptr)
      (void)plainroot_ui_widget_remove_child_v1(open_documents_list_, item);
    (void)plainroot_ui_widget_destroy_subtree_v1(item);
  }
  open_document_items_.clear();
}

void EditorUi::refresh_open_documents() {
  if (open_documents_list_ == nullptr) return;
  clear_open_document_items();
  std::size_t untitled_index = 0;
  try {
    open_document_items_.reserve(open_documents_.size());
    for (const auto& state : open_documents_) {
      std::string label;
      std::string accessible_name;
      if (state->document.has_path()) {
        label =
            std::filesystem::path(state->document.path()).filename().native();
        if (label.empty()) label = state->document.path();
        accessible_name = state->document.path();
      } else {
        char untitled[64]{};
        std::snprintf(untitled, sizeof(untitled), _("Untitled file %zu"),
                      ++untitled_index);
        label = untitled;
        accessible_name = label;
      }
      bool dirty = state->document.dirty();
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
      if (state->large_document != nullptr)
        dirty = state->large_document->dirty();
#endif
      if (dirty) label += " *";

      auto* row = plainroot_ui_list_item_create_v1(context_, 0.0F);
      auto* select = plainroot_ui_button_create_v1(
          context_, label.data(), length(label), 1.0F,
          button_activated, this);
      char close_name[1024]{};
      std::snprintf(close_name, sizeof(close_name), _("Close %s"),
                    accessible_name.c_str());
      auto* close = plainroot_ui_icon_button_create_v1(
          context_, PLAINROOT_UI_ICON_CLOSE, close_name, length(close_name),
          0.0F, button_activated, this);
      const bool configured =
          row != nullptr && select != nullptr && close != nullptr &&
          plainroot_ui_widget_set_text_direction_v1(row, text_direction_) ==
              PLAINROOT_UI_RESULT_OK &&
          plainroot_ui_widget_set_text_direction_v1(select, text_direction_) ==
              PLAINROOT_UI_RESULT_OK &&
          plainroot_ui_button_set_style_v1(
              select, state.get() == active_open_document_
                          ? PLAINROOT_UI_BUTTON_STYLE_FILLED_TONAL
                          : PLAINROOT_UI_BUTTON_STYLE_OUTLINED) ==
              PLAINROOT_UI_RESULT_OK &&
          plainroot_ui_widget_set_accessible_name_v1(
              select, accessible_name.data(), length(accessible_name)) ==
              PLAINROOT_UI_RESULT_OK &&
          plainroot_ui_widget_set_tooltip_v1(
              select, accessible_name.data(), length(accessible_name)) ==
              PLAINROOT_UI_RESULT_OK &&
          plainroot_ui_widget_set_tooltip_v1(
              close, close_name, length(close_name)) == PLAINROOT_UI_RESULT_OK;
      const bool select_attached = configured && append_child(row, select);
      const bool close_attached =
          select_attached && append_child(row, close);
      const bool row_attached =
          close_attached && append_child(open_documents_list_, row);
      if (!row_attached) {
        if (row != nullptr) {
          if (!select_attached && select != nullptr)
            (void)plainroot_ui_widget_destroy_subtree_v1(select);
          if (!close_attached && close != nullptr)
            (void)plainroot_ui_widget_destroy_subtree_v1(close);
          (void)plainroot_ui_widget_destroy_subtree_v1(row);
        } else {
          if (select != nullptr)
            (void)plainroot_ui_widget_destroy_subtree_v1(select);
          if (close != nullptr)
            (void)plainroot_ui_widget_destroy_subtree_v1(close);
        }
        set_status(_("Unable to update open documents."));
        break;
      }
      try {
        open_document_items_.push_back(row);
        open_document_select_ids_.emplace(select, state->id);
        open_document_close_ids_.emplace(close, state->id);
      } catch (...) {
        open_document_items_.erase(
            std::remove(open_document_items_.begin(),
                        open_document_items_.end(), row),
            open_document_items_.end());
        open_document_select_ids_.erase(select);
        open_document_close_ids_.erase(close);
        (void)plainroot_ui_widget_remove_child_v1(open_documents_list_, row);
        (void)plainroot_ui_widget_destroy_subtree_v1(row);
        set_status(_("Unable to update open documents."));
        break;
      }
    }
  } catch (...) {
    set_status(_("Unable to update open documents."));
  }
  update_sidebar_visibility();
  if (window_ != nullptr)
    (void)plainroot_toolkit_window_request_redraw(window_);
}

}  // namespace plainroot::editor
