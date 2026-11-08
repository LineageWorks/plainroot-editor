#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/theme.h>

#include <algorithm>
#include <cstdio>
#include <string_view>
#include <utility>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

std::uint32_t length(std::string_view text) {
  return static_cast<std::uint32_t>(text.size());
}

bool append_child(plainroot_ui_widget* parent, plainroot_ui_widget* child) {
  return parent != nullptr && child != nullptr &&
         plainroot_ui_widget_add_child_v1(parent, child) ==
             PLAINROOT_UI_RESULT_OK;
}

}  // namespace

void EditorUi::clear_recovery_draft_items() {
  recovery_draft_ids_.clear();
  recovery_draft_close_ids_.clear();
  for (auto* item : recovery_draft_items_) {
    if (item == nullptr) continue;
    if (recovery_draft_list_ != nullptr)
      (void)plainroot_ui_widget_remove_child_v1(recovery_draft_list_, item);
    (void)plainroot_ui_widget_destroy_subtree_v1(item);
  }
  recovery_draft_items_.clear();
}

void EditorUi::refresh_recovery_drafts() {
  if (recovery_draft_list_ == nullptr) return;
  clear_recovery_draft_items();
  try {
    recovery_draft_items_.reserve(recovery_drafts_.size());
    for (std::size_t index = 0; index < recovery_drafts_.size(); ++index) {
      char label[64]{};
      const char* format = _("Untitled file %zu");
      std::snprintf(label, sizeof(label), format, index + 1);
      auto* item = plainroot_ui_list_item_create_v1(context_, 0.0F);
      auto* button = plainroot_ui_button_create_v1(
          context_, label, length(label), 0.0F, button_activated, this);
      char close_label[1024]{};
      std::snprintf(close_label, sizeof(close_label), _("Close %s"), label);
      auto* close_button = plainroot_ui_icon_button_create_v1(
          context_, PLAINROOT_UI_ICON_CLOSE, close_label,
          length(close_label), 0.0F, button_activated, this);
      if (item == nullptr || button == nullptr || close_button == nullptr ||
          plainroot_ui_widget_set_text_direction_v1(item, text_direction_) !=
              PLAINROOT_UI_RESULT_OK ||
          plainroot_ui_button_set_style_v1(
              button, PLAINROOT_UI_BUTTON_STYLE_FLAT) !=
              PLAINROOT_UI_RESULT_OK ||
          plainroot_ui_widget_set_flex_v1(button, 1.0F) !=
              PLAINROOT_UI_RESULT_OK ||
          plainroot_ui_widget_set_text_direction_v1(button, text_direction_) !=
              PLAINROOT_UI_RESULT_OK ||
          plainroot_ui_widget_set_tooltip_v1(
              close_button, close_label, length(close_label)) !=
              PLAINROOT_UI_RESULT_OK) {
        if (button != nullptr)
          (void)plainroot_ui_widget_destroy_subtree_v1(button);
        if (close_button != nullptr)
          (void)plainroot_ui_widget_destroy_subtree_v1(close_button);
        if (item != nullptr)
          (void)plainroot_ui_widget_destroy_subtree_v1(item);
        set_status(_("Unable to build the recovery draft list."));
        break;
      }
      const bool button_attached = append_child(item, button);
      const bool close_attached =
          button_attached && append_child(item, close_button);
      const bool item_attached =
          close_attached && append_child(recovery_draft_list_, item);
      if (!item_attached) {
        if (!button_attached)
          (void)plainroot_ui_widget_destroy_subtree_v1(button);
        if (!close_attached)
          (void)plainroot_ui_widget_destroy_subtree_v1(close_button);
        (void)plainroot_ui_widget_destroy_subtree_v1(item);
        set_status(_("Unable to build the recovery draft list."));
        break;
      }
      try {
        recovery_draft_items_.push_back(item);
        recovery_draft_ids_.emplace(button, recovery_drafts_[index].id);
        recovery_draft_close_ids_.emplace(close_button,
                                          recovery_drafts_[index].id);
      } catch (...) {
        recovery_draft_items_.erase(
            std::remove(recovery_draft_items_.begin(),
                        recovery_draft_items_.end(), item),
            recovery_draft_items_.end());
        recovery_draft_ids_.erase(button);
        recovery_draft_close_ids_.erase(close_button);
        (void)plainroot_ui_widget_destroy_subtree_v1(item);
        set_status(_("Unable to build the recovery draft list."));
        break;
      }
    }
  } catch (...) {
    set_status(_("Unable to build the recovery draft list."));
  }

  update_sidebar_visibility();
  update_sidebar_selection();
  if (window_ != nullptr)
    (void)plainroot_toolkit_window_request_redraw(window_);
}

void EditorUi::update_sidebar_visibility() {
  const bool has_folder = !folder_path_.empty();
  const bool has_open_documents = !open_documents_.empty();
  const bool visible =
      has_open_documents || has_folder || !recovery_drafts_.empty();
  if (folder_sidebar_ != nullptr)
    (void)plainroot_ui_widget_set_visible_v1(folder_sidebar_, visible ? 1 : 0);
  if (open_documents_disclosure_ != nullptr)
    (void)plainroot_ui_widget_set_visible_v1(
        open_documents_disclosure_, has_open_documents ? 1 : 0);
  if (recovery_disclosure_ != nullptr)
    (void)plainroot_ui_widget_set_visible_v1(recovery_disclosure_,
                                             recovery_drafts_.empty() ? 0 : 1);
  if (folder_disclosure_ != nullptr)
    (void)plainroot_ui_widget_set_visible_v1(folder_disclosure_,
                                             has_folder ? 1 : 0);
  if (folder_close_button_ != nullptr) {
    const bool folder_open = !folder_path_.empty();
    (void)plainroot_ui_widget_set_visible_v1(folder_close_button_,
                                             folder_open ? 1 : 0);
    (void)plainroot_ui_widget_set_enabled_v1(folder_close_button_,
                                             folder_open ? 1 : 0);
  }
  if (folder_heading_ != nullptr)
    (void)plainroot_ui_widget_set_visible_v1(folder_heading_,
                                             has_folder ? 1 : 0);
  if (folder_tree_ != nullptr)
    (void)plainroot_ui_widget_set_visible_v1(folder_tree_, has_folder ? 1 : 0);
  if (folder_empty_label_ != nullptr) {
    plainroot_ui_tree_node_info_v1 root_info{};
    root_info.struct_size = sizeof(root_info);
    const bool empty = folder_root_node_id_ != 0 && folder_tree_ != nullptr &&
        plainroot_ui_tree_get_node_info_v1(
            folder_tree_, folder_root_node_id_, &root_info) ==
            PLAINROOT_UI_RESULT_OK &&
        root_info.children_state == PLAINROOT_UI_TREE_CHILDREN_LOADED &&
        root_info.child_count == 0;
    (void)plainroot_ui_widget_set_visible_v1(
        folder_empty_label_, empty ? 1 : 0);
  }
  update_file_navigation_layout(visible);
}

void EditorUi::update_active_draft(bool create_if_empty) {
  if (document_ == nullptr) return;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (current_document_is_large()) return;
#endif
  if (document_->has_path()) {
    discard_active_draft();
    return;
  }
  if (document_->text().empty() && active_open_document_->draft_id.empty() &&
      !create_if_empty) {
    return;
  }
  if (!draft_store_.available()) {
    set_status(_("Unable to save the recovery draft."));
    return;
  }

  const bool is_new = active_open_document_->draft_id.empty();
  if (is_new) {
    try {
      active_open_document_->draft_id = draft_store_.create_id();
      DraftStore::Entry entry;
      entry.id = active_open_document_->draft_id;
      entry.path = draft_store_.path_for(active_open_document_->draft_id);
      entry.modified_seconds = std::chrono::duration_cast<
                                   std::chrono::seconds>(
                                   std::chrono::system_clock::now()
                                       .time_since_epoch())
                                   .count();
      recovery_drafts_.insert(recovery_drafts_.begin(), std::move(entry));
    } catch (...) {
      active_open_document_->draft_id.clear();
      set_status(_("Unable to save the recovery draft."));
      return;
    }
  }

  if (!draft_store_.schedule(active_open_document_->draft_id,
                             document_->text(), is_new)) {
    if (is_new) {
      recovery_drafts_.erase(
          std::remove_if(recovery_drafts_.begin(), recovery_drafts_.end(),
                         [this](const DraftStore::Entry& entry) {
                           return entry.id == active_open_document_->draft_id;
                         }),
          recovery_drafts_.end());
      active_open_document_->draft_id.clear();
    }
    set_status(_("Unable to save the recovery draft."));
  }
  if (is_new) {
    refresh_recovery_drafts();
    persist_session_state();
  }
}

bool EditorUi::checkpoint_active_draft(bool wait_for_write) {
  if (active_open_document_ == nullptr ||
      active_open_document_->draft_id.empty())
    return true;
  if (document_ == nullptr || document_->has_path() ||
      !draft_store_.schedule(active_open_document_->draft_id,
                             document_->text(), true)) {
    set_status(_("Unable to save the recovery draft."));
    return false;
  }
  if (!wait_for_write) return true;

  draft_store_.flush();
  if (draft_store_.take_error().has_value()) {
    set_status(_("Unable to save the recovery draft."));
    return false;
  }
  return true;
}

void EditorUi::discard_active_draft() {
  if (active_open_document_ == nullptr) return;
  if (active_open_document_->draft_id.empty()) return;
  const std::string id = std::move(active_open_document_->draft_id);
  active_open_document_->draft_id.clear();
  draft_store_.remove(id);
  recovery_drafts_.erase(
      std::remove_if(recovery_drafts_.begin(), recovery_drafts_.end(),
                     [&id](const DraftStore::Entry& entry) {
                       return entry.id == id;
                     }),
      recovery_drafts_.end());
  refresh_recovery_drafts();
}

void EditorUi::open_recovery_draft_now(std::string id) {
  if (id.empty() || (active_open_document_ != nullptr &&
                     id == active_open_document_->draft_id))
    return;
  const std::string path = draft_store_.path_for(id);
  if (path.empty()) {
    set_status(_("Unable to recover this draft."));
    return;
  }
  if (document_ != nullptr && active_open_document_ != nullptr &&
      !document_->has_path() &&
      !active_open_document_->draft_id.empty() &&
      !checkpoint_active_draft(true))
    return;
  open_path_now(path, true, std::move(id));
}

}  // namespace plainroot::editor
