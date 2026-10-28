#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/content.h>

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

bool valid_utf8(std::string_view text) {
  const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
  std::size_t index = 0;
  while (index < text.size()) {
    const unsigned char first = bytes[index++];
    if (first < 0x80U) continue;
    std::uint32_t codepoint = 0;
    std::size_t continuation_count = 0;
    if ((first & 0xe0U) == 0xc0U) {
      codepoint = first & 0x1fU;
      continuation_count = 1;
      if (codepoint < 2U) return false;
    } else if ((first & 0xf0U) == 0xe0U) {
      codepoint = first & 0x0fU;
      continuation_count = 2;
    } else if ((first & 0xf8U) == 0xf0U) {
      codepoint = first & 0x07U;
      continuation_count = 3;
    } else {
      return false;
    }
    if (index + continuation_count > text.size()) return false;
    for (std::size_t count = 0; count < continuation_count; ++count) {
      const unsigned char next = bytes[index++];
      if ((next & 0xc0U) != 0x80U) return false;
      codepoint = (codepoint << 6U) | (next & 0x3fU);
    }
    if ((continuation_count == 2 && codepoint < 0x800U) ||
        (continuation_count == 3 && codepoint < 0x10000U) ||
        codepoint > 0x10ffffU ||
        (codepoint >= 0xd800U && codepoint <= 0xdfffU))
      return false;
  }
  return true;
}

bool append_child(plainroot_ui_widget* parent, plainroot_ui_widget* child) {
  return parent != nullptr && child != nullptr &&
         plainroot_ui_widget_add_child_v1(parent, child) ==
             PLAINROOT_UI_RESULT_OK;
}

} // namespace

void EditorUi::start_folder_listing(std::string path) {
  if (open_pending_ || folder_listing_pending_) {
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
  if (path.empty()) {
    set_status(_("Select a folder to continue."));
    return;
  }
  pending_folder_path_ = std::move(path);
  folder_listing_pending_ = true;
  if (folder_disclosure_ != nullptr)
    (void)plainroot_ui_disclosure_set_expanded_v1(folder_disclosure_, 1);
  update_sidebar_visibility();
  set_status(_("Loading folder…"));
  if (window_ != nullptr)
    (void)plainroot_toolkit_window_request_redraw(window_);

  const auto result = filesystem_executor_.list_directory(
      pending_folder_path_, folder_list_request_,
      [this](plainroot::core::filesystem::AsyncRequest& request,
             plainroot_core_fs_result_v1 completion_result,
             std::int32_t native_error) {
        complete_folder_listing(request, completion_result, native_error);
      });
  if (result != PLAINROOT_CORE_FS_OK) {
    folder_listing_pending_ = false;
    folder_list_request_ = {};
    pending_folder_path_.clear();
    update_sidebar_visibility();
    set_status(_("Unable to list this folder."));
  }
}

void EditorUi::close_folder() {
  if (folder_listing_pending_) {
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
  if (folder_path_.empty()) return;
  clear_folder_file_items();
  folder_path_.clear();
  update_sidebar_visibility();
  update_sidebar_selection();
  set_status(_("Folder closed."));
  if (window_ != nullptr)
    (void)plainroot_toolkit_window_request_redraw(window_);
}

void EditorUi::complete_folder_listing(
    plainroot::core::filesystem::AsyncRequest& request,
    plainroot_core_fs_result_v1 result, std::int32_t native_error) {
  (void)native_error;
  folder_listing_pending_ = false;
  if (shutting_down_filesystem_.load()) {
    folder_list_request_ = {};
    pending_folder_path_.clear();
    return;
  }
  if (result != PLAINROOT_CORE_FS_OK) {
    set_status(_("Unable to list this folder."));
    folder_list_request_ = {};
    pending_folder_path_.clear();
    update_sidebar_visibility();
    return;
  }

  plainroot::core::filesystem::DirectoryListing listing;
  result = request.take_listing(listing);
  if (result != PLAINROOT_CORE_FS_OK) {
    set_status(_("Unable to list this folder."));
    folder_list_request_ = {};
    pending_folder_path_.clear();
    update_sidebar_visibility();
    return;
  }

  clear_folder_file_items();
  folder_path_ = std::move(pending_folder_path_);
  if (folder_disclosure_ != nullptr)
    (void)plainroot_ui_disclosure_set_expanded_v1(folder_disclosure_, 1);
  for (std::size_t index = 0; index < listing.size(); ++index) {
    plainroot::core::filesystem::Entry entry;
    if (listing.get(index, entry) != PLAINROOT_CORE_FS_OK ||
        entry.kind != PLAINROOT_CORE_FS_ENTRY_REGULAR_FILE ||
        !valid_utf8(entry.name))
      continue;

    const std::string name(entry.name);
    auto* item = plainroot_ui_list_item_create_v1(context_, 0.0F);
    auto* button = plainroot_ui_button_create_v1(
        context_, name.data(), length(name), 0.0F, button_activated, this);
    char close_label[1024]{};
    std::snprintf(close_label, sizeof(close_label), _("Close %s"),
                  name.c_str());
    auto* close_button = plainroot_ui_icon_button_create_v1(
        context_, PLAINROOT_UI_ICON_CLOSE, close_label, length(close_label),
        0.0F, button_activated, this);
    if (item == nullptr || button == nullptr || close_button == nullptr ||
        plainroot_ui_widget_set_text_direction_v1(item, text_direction_) !=
            PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_button_set_style_v1(
            button, PLAINROOT_UI_BUTTON_STYLE_FLAT) != PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_flex_v1(button, 1.0F) !=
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
      set_status(_("Unable to build the folder file list."));
      break;
    }

    const bool button_attached = append_child(item, button);
    const bool close_attached =
        button_attached && append_child(item, close_button);
    const bool item_attached =
        close_attached && append_child(folder_file_list_, item);
    if (!item_attached) {
      if (!button_attached)
        (void)plainroot_ui_widget_destroy_subtree_v1(button);
      if (!close_attached)
        (void)plainroot_ui_widget_destroy_subtree_v1(close_button);
      (void)plainroot_ui_widget_destroy_subtree_v1(item);
      set_status(_("Unable to build the folder file list."));
      break;
    }

    const std::string path =
        (std::filesystem::path(folder_path_) / name).native();
    try {
      folder_file_items_.push_back(item);
      folder_file_paths_.emplace(button, path);
      folder_file_close_paths_.emplace(close_button, path);
    } catch (...) {
      folder_file_items_.erase(
          std::remove(folder_file_items_.begin(), folder_file_items_.end(), item),
          folder_file_items_.end());
      folder_file_paths_.erase(button);
      folder_file_close_paths_.erase(close_button);
      (void)plainroot_ui_widget_destroy_subtree_v1(item);
      set_status(_("Unable to build the folder file list."));
      break;
    }
  }

  update_sidebar_selection();
  update_sidebar_visibility();
  set_status(_("Folder opened."));
  if (window_ != nullptr)
    (void)plainroot_toolkit_window_request_redraw(window_);
  folder_list_request_ = {};
}

void EditorUi::clear_folder_file_items() {
  folder_file_paths_.clear();
  folder_file_close_paths_.clear();
  for (auto* item : folder_file_items_) {
    if (item == nullptr) continue;
    if (folder_file_list_ != nullptr)
      (void)plainroot_ui_widget_remove_child_v1(folder_file_list_, item);
    (void)plainroot_ui_widget_destroy_subtree_v1(item);
  }
  folder_file_items_.clear();
}

void EditorUi::update_sidebar_selection() {
  for (const auto& [button, id] : recovery_draft_ids_) {
    const auto* open_document = find_open_document_by_draft(id);
    const auto style = active_open_document_ != nullptr &&
                               open_document == active_open_document_
                           ? PLAINROOT_UI_BUTTON_STYLE_FILLED_TONAL
                       : open_document != nullptr
                           ? PLAINROOT_UI_BUTTON_STYLE_OUTLINED
                           : PLAINROOT_UI_BUTTON_STYLE_FLAT;
    (void)plainroot_ui_button_set_style_v1(button, style);
  }
  for (const auto& [button, id] : recovery_draft_close_ids_) {
    const bool is_open = find_open_document_by_draft(id) != nullptr;
    (void)plainroot_ui_widget_set_visible_v1(button, is_open ? 1 : 0);
    (void)plainroot_ui_widget_set_enabled_v1(
        button, is_open && !open_pending_ && !folder_listing_pending_ ? 1 : 0);
  }
  for (const auto& [button, path] : folder_file_paths_) {
    const auto* open_document = find_open_document_by_path(path);
    const auto style = active_open_document_ != nullptr &&
                               open_document == active_open_document_
                           ? PLAINROOT_UI_BUTTON_STYLE_FILLED_TONAL
                       : open_document != nullptr
                           ? PLAINROOT_UI_BUTTON_STYLE_OUTLINED
                           : PLAINROOT_UI_BUTTON_STYLE_FLAT;
    (void)plainroot_ui_button_set_style_v1(button, style);
  }
  for (const auto& [button, path] : folder_file_close_paths_) {
    const bool is_open = find_open_document_by_path(path) != nullptr;
    (void)plainroot_ui_widget_set_visible_v1(button, is_open ? 1 : 0);
    (void)plainroot_ui_widget_set_enabled_v1(
        button, is_open && !open_pending_ && !folder_listing_pending_ ? 1 : 0);
  }
}

} // namespace plainroot::editor
