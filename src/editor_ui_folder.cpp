#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/content.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <limits>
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

void complete_load_error(plainroot_ui_widget* tree, std::uint64_t node_id,
                         std::uint64_t token, const char* message) {
  if (tree == nullptr || message == nullptr) return;
  std::uint8_t accepted = 0;
  (void)plainroot_ui_tree_complete_children_v1(
      tree, node_id, token, nullptr, 0, PLAINROOT_UI_TREE_CHILDREN_ERROR,
      message, length(message), &accepted);
}

}  // namespace

void EditorUi::start_folder_listing(std::string path) {
  if (open_pending_) {
    set_status(_("Please wait for the current file operation to finish."));
    return;
  }
  if (path.empty() || !valid_utf8(path)) {
    set_status(_("Select a folder to continue."));
    return;
  }

  clear_folder_tree();
  ++folder_generation_;
  if (folder_generation_ == 0) ++folder_generation_;
  folder_path_ = std::move(path);

  std::string name = std::filesystem::path(folder_path_).filename().native();
  if (name.empty()) name = folder_path_;
  if (!valid_utf8(name) || next_folder_node_id_ == 0 ||
      next_folder_node_id_ == std::numeric_limits<std::uint64_t>::max()) {
    folder_path_.clear();
    set_status(_("Unable to list this folder."));
    update_sidebar_visibility();
    return;
  }

  FolderNode root;
  root.id = next_folder_node_id_++;
  root.path = folder_path_;
  root.name = std::move(name);
  root.directory = true;
  const std::uint64_t root_id = root.id;

  plainroot_ui_tree_node_v1 descriptor{};
  descriptor.struct_size = sizeof(descriptor);
  descriptor.id = root.id;
  descriptor.sibling_order = 0;
  descriptor.label_utf8 = root.name.data();
  descriptor.label_length = length(root.name);
  descriptor.description_utf8 = root.path.data();
  descriptor.description_length = length(root.path);
  descriptor.icon = PLAINROOT_UI_ICON_FOLDER;
  descriptor.enabled = 1;
  descriptor.visible = 1;
  descriptor.selectable = 1;
  descriptor.can_have_children = 1;
  descriptor.expanded = 1;
  descriptor.children_state = PLAINROOT_UI_TREE_CHILDREN_UNLOADED;

  try {
    folder_nodes_.emplace(root.id, root);
    folder_node_ids_by_path_.emplace(root.path, root.id);
  } catch (...) {
    folder_nodes_.clear();
    folder_node_ids_by_path_.clear();
    folder_path_.clear();
    set_status(_("Unable to list this folder."));
    update_sidebar_visibility();
    return;
  }
  folder_root_node_id_ = root_id;
  if (plainroot_ui_tree_apply_nodes_v1(folder_tree_, &descriptor, 1) !=
      PLAINROOT_UI_RESULT_OK) {
    clear_folder_tree();
    folder_path_.clear();
    set_status(_("Unable to list this folder."));
    update_sidebar_visibility();
    return;
  }
  if (folder_disclosure_ != nullptr)
    (void)plainroot_ui_disclosure_set_expanded_v1(folder_disclosure_, 1);
  update_sidebar_visibility();
  update_sidebar_selection();
  persist_session_state();
  set_status(_("Loading folder…"));
  if (window_ != nullptr)
    (void)plainroot_toolkit_window_request_redraw(window_);
}

void EditorUi::close_folder() {
  if (folder_path_.empty()) return;
  clear_folder_tree();
  ++folder_generation_;
  if (folder_generation_ == 0) ++folder_generation_;
  folder_path_.clear();
  update_sidebar_visibility();
  update_sidebar_selection();
  persist_session_state();
  set_status(_("Folder closed."));
  if (window_ != nullptr)
    (void)plainroot_toolkit_window_request_redraw(window_);
}

void EditorUi::clear_folder_tree() {
  for (auto& [token, load] : folder_loads_) {
    if (load.folder_generation != folder_generation_) continue;
    if (folder_tree_ != nullptr)
      (void)plainroot_ui_tree_cancel_children_v1(
          folder_tree_, load.node_id, token);
    (void)load.request.cancel();
  }
  if (folder_tree_ != nullptr && folder_root_node_id_ != 0) {
    const std::uint64_t root_id = folder_root_node_id_;
    (void)plainroot_ui_tree_remove_nodes_v1(folder_tree_, &root_id, 1);
  }
  folder_nodes_.clear();
  folder_node_ids_by_path_.clear();
  folder_root_node_id_ = 0;
  if (folder_tree_ != nullptr)
    (void)plainroot_ui_tree_set_selected_v1(folder_tree_, 0);
}

void EditorUi::handle_tree_event(const plainroot_ui_tree_event_v1* event) {
  if (event == nullptr) return;
  if (event->kind == PLAINROOT_UI_TREE_EVENT_CHILDREN_REQUESTED) {
    start_folder_children_load(event->node_id, event->request_token);
    return;
  }
  const auto found = folder_nodes_.find(event->node_id);
  if (found == folder_nodes_.end()) return;
  if (event->kind == PLAINROOT_UI_TREE_EVENT_NODE_ACTIVATED) {
    if (found->second.directory) {
      plainroot_ui_tree_node_info_v1 information{};
      information.struct_size = sizeof(information);
      if (plainroot_ui_tree_get_node_info_v1(
              folder_tree_, event->node_id, &information) ==
          PLAINROOT_UI_RESULT_OK)
        (void)plainroot_ui_tree_set_expanded_v1(
            folder_tree_, event->node_id, information.expanded ? 0U : 1U);
      return;
    }
    submit_open_path(found->second.path);
    close_file_navigation_after_selection(false);
    return;
  }
  if (event->kind == PLAINROOT_UI_TREE_EVENT_ACTION_ACTIVATED &&
      event->action_id == 1) {
    if (auto* open = find_open_document_by_path(found->second.path);
        open != nullptr)
      request_close_open_document(open->id);
  }
}

void EditorUi::start_folder_children_load(std::uint64_t node_id,
                                          std::uint64_t request_token) {
  const auto node = folder_nodes_.find(node_id);
  if (node == folder_nodes_.end() || !node->second.directory ||
      request_token == 0 || folder_tree_ == nullptr)
    return;

  PendingFolderLoad load;
  load.node_id = node_id;
  load.request_token = request_token;
  load.folder_generation = folder_generation_;
  try {
    auto [pending, inserted] = folder_loads_.emplace(request_token,
                                                     std::move(load));
    if (!inserted) return;
    const auto result = filesystem_executor_.list_directory(
        node->second.path, pending->second.request,
        [this, request_token](
            plainroot::core::filesystem::AsyncRequest& request,
            plainroot_core_fs_result_v1 completion_result,
            std::int32_t native_error) {
          complete_folder_children_load(request_token, request,
                                        completion_result, native_error);
        });
    if (result != PLAINROOT_CORE_FS_OK) {
      const auto pending_generation = pending->second.folder_generation;
      folder_loads_.erase(pending);
      const char* message = _("Unable to list this folder.");
      if (pending_generation == folder_generation_)
        complete_load_error(folder_tree_, node_id, request_token, message);
      set_status(message);
      update_sidebar_visibility();
      return;
    }
    if (node_id == folder_root_node_id_)
      set_status(_("Loading folder…"));
    update_sidebar_visibility();
    if (window_ != nullptr)
      (void)plainroot_toolkit_window_request_redraw(window_);
  } catch (...) {
    folder_loads_.erase(request_token);
    const char* message = _("Unable to list this folder.");
    complete_load_error(folder_tree_, node_id, request_token, message);
    set_status(message);
  }
}

void EditorUi::complete_folder_children_load(
    std::uint64_t request_token,
    plainroot::core::filesystem::AsyncRequest& request,
    plainroot_core_fs_result_v1 result, std::int32_t native_error) {
  (void)native_error;
  const auto pending = folder_loads_.find(request_token);
  if (pending == folder_loads_.end()) return;
  const std::uint64_t node_id = pending->second.node_id;
  const std::uint64_t generation = pending->second.folder_generation;
  if (generation != folder_generation_ || shutting_down_filesystem_.load()) {
    folder_loads_.erase(pending);
    return;
  }
  const auto parent = folder_nodes_.find(node_id);
  if (parent == folder_nodes_.end()) {
    folder_loads_.erase(pending);
    return;
  }
  if (result != PLAINROOT_CORE_FS_OK) {
    const char* message = _("Unable to list this folder.");
    complete_load_error(folder_tree_, node_id, request_token, message);
    folder_loads_.erase(pending);
    set_status(message);
    update_sidebar_visibility();
    if (window_ != nullptr)
      (void)plainroot_toolkit_window_request_redraw(window_);
    return;
  }

  plainroot::core::filesystem::DirectoryListing listing;
  result = request.take_listing(listing);
  if (result != PLAINROOT_CORE_FS_OK) {
    const char* message = _("Unable to list this folder.");
    complete_load_error(folder_tree_, node_id, request_token, message);
    folder_loads_.erase(pending);
    set_status(message);
    return;
  }

  try {
    std::vector<FolderNode> added_nodes;
    std::vector<plainroot_ui_tree_node_v1> descriptors;
    std::vector<plainroot_ui_tree_action_v1> actions;
    std::vector<std::string> action_names;
    added_nodes.reserve(listing.size());
    descriptors.reserve(listing.size());
    actions.reserve(listing.size());
    action_names.reserve(listing.size());

    for (std::size_t index = 0; index < listing.size(); ++index) {
      plainroot::core::filesystem::Entry entry;
      if (listing.get(index, entry) != PLAINROOT_CORE_FS_OK ||
          (entry.kind != PLAINROOT_CORE_FS_ENTRY_DIRECTORY &&
           entry.kind != PLAINROOT_CORE_FS_ENTRY_REGULAR_FILE) ||
          entry.name.empty() || !valid_utf8(entry.name))
        continue;
      if (next_folder_node_id_ == 0 ||
          next_folder_node_id_ == std::numeric_limits<std::uint64_t>::max())
        throw std::bad_alloc();

      FolderNode child;
      child.id = next_folder_node_id_++;
      child.parent_id = node_id;
      child.sibling_order = index;
      child.name.assign(entry.name);
      child.path = (std::filesystem::path(parent->second.path) /
                    std::filesystem::path(child.name)).native();
      child.directory = entry.kind == PLAINROOT_CORE_FS_ENTRY_DIRECTORY;
      if (!child.directory) {
        if (auto* open = find_open_document_by_path(child.path); open != nullptr) {
          child.open_document_id = open->id;
          child.close_action_enabled = !open_pending_;
        }
      }
      added_nodes.push_back(std::move(child));
      const auto& stored = added_nodes.back();

      plainroot_ui_tree_node_v1 descriptor{};
      descriptor.struct_size = sizeof(descriptor);
      descriptor.id = stored.id;
      descriptor.parent_id = stored.parent_id;
      descriptor.sibling_order = stored.sibling_order;
      descriptor.label_utf8 = stored.name.data();
      descriptor.label_length = length(stored.name);
      descriptor.description_utf8 = stored.path.data();
      descriptor.description_length = length(stored.path);
      descriptor.icon = stored.directory ? PLAINROOT_UI_ICON_FOLDER
                                         : PLAINROOT_UI_ICON_INSERT_DRIVE_FILE;
      descriptor.enabled = 1;
      descriptor.visible = 1;
      descriptor.selectable = 1;
      descriptor.can_have_children = stored.directory ? 1U : 0U;
      descriptor.expanded = 0;
      descriptor.children_state = stored.directory
          ? PLAINROOT_UI_TREE_CHILDREN_UNLOADED
          : PLAINROOT_UI_TREE_CHILDREN_LOADED;
      if (!stored.directory) {
        char accessible_name[1024]{};
        std::snprintf(accessible_name, sizeof(accessible_name), _("Close %s"),
                      stored.name.c_str());
        action_names.emplace_back(accessible_name);
        plainroot_ui_tree_action_v1 action{};
        action.struct_size = sizeof(action);
        action.id = 1;
        action.icon = PLAINROOT_UI_ICON_CLOSE;
        action.accessible_name_utf8 = action_names.back().data();
        action.accessible_name_length = length(action_names.back());
        action.flags = stored.open_document_id != 0
            ? PLAINROOT_UI_TREE_ACTION_VISIBLE |
                  (stored.close_action_enabled
                       ? static_cast<std::uint32_t>(
                             PLAINROOT_UI_TREE_ACTION_ENABLED)
                       : 0U)
            : 0U;
        actions.push_back(action);
        descriptor.actions = &actions.back();
        descriptor.action_count = 1;
      }
      descriptors.push_back(descriptor);
    }

    auto next_nodes = folder_nodes_;
    auto next_paths = folder_node_ids_by_path_;
    next_nodes.reserve(next_nodes.size() + added_nodes.size());
    next_paths.reserve(next_paths.size() + added_nodes.size());
    for (const auto& child : added_nodes) {
      if (!next_nodes.emplace(child.id, child).second ||
          !next_paths.emplace(child.path, child.id).second)
        throw std::bad_alloc();
    }

    std::uint8_t accepted = 0;
    const auto completion_result = plainroot_ui_tree_complete_children_v1(
        folder_tree_, node_id, request_token, descriptors.data(),
        descriptors.size(), PLAINROOT_UI_TREE_CHILDREN_LOADED, nullptr, 0,
        &accepted);
    if (completion_result == PLAINROOT_UI_RESULT_OK && accepted != 0) {
      folder_nodes_.swap(next_nodes);
      folder_node_ids_by_path_.swap(next_paths);
      folder_loads_.erase(pending);
      update_sidebar_selection();
      update_sidebar_visibility();
      if (node_id == folder_root_node_id_)
        set_status(_("Folder opened."));
      if (window_ != nullptr)
        (void)plainroot_toolkit_window_request_redraw(window_);
      return;
    }
    const char* message = _("Unable to list this folder.");
    folder_loads_.erase(pending);
    if (completion_result != PLAINROOT_UI_RESULT_OK)
      complete_load_error(folder_tree_, node_id, request_token, message);
    set_status(message);
  } catch (...) {
    const char* message = _("Unable to list this folder.");
    complete_load_error(folder_tree_, node_id, request_token, message);
    folder_loads_.erase(request_token);
    set_status(message);
  }
  update_sidebar_visibility();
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
        button, is_open && !open_pending_ ? 1 : 0);
  }
  update_folder_tree_rows();
}

void EditorUi::update_folder_tree_rows() {
  if (folder_tree_ == nullptr || folder_nodes_.empty()) return;
  try {
    struct RowUpdate {
      std::uint64_t id;
      std::uint64_t open_document_id;
      bool close_action_enabled;
    };
    std::vector<RowUpdate> updates;
    updates.reserve(open_documents_.size() + 1U);
    for (const auto& [id, node] : folder_nodes_) {
      if (node.directory) continue;
      std::uint64_t open_document_id = node.open_document_id;
      if (open_document_id == 0) {
        if (const auto* open = find_open_document_by_path(node.path);
            open != nullptr)
          open_document_id = open->id;
      }
      if (open_document_id != 0 &&
          find_open_document(open_document_id) == nullptr)
        open_document_id = 0;
      const bool enabled = open_document_id != 0 && !open_pending_;
      if (node.open_document_id != open_document_id ||
          node.close_action_enabled != enabled)
        updates.push_back({id, open_document_id, enabled});
    }

    std::vector<plainroot_ui_tree_node_v1> descriptors;
    std::vector<plainroot_ui_tree_action_v1> actions;
    std::vector<std::string> action_names;
    descriptors.reserve(updates.size());
    actions.reserve(updates.size());
    action_names.reserve(updates.size());
    for (const RowUpdate& update : updates) {
      const auto& node = folder_nodes_.at(update.id);
      char accessible_name[1024]{};
      std::snprintf(accessible_name, sizeof(accessible_name), _("Close %s"),
                    node.name.c_str());
      action_names.emplace_back(accessible_name);
      plainroot_ui_tree_action_v1 action{};
      action.struct_size = sizeof(action);
      action.id = 1;
      action.icon = PLAINROOT_UI_ICON_CLOSE;
      action.accessible_name_utf8 = action_names.back().data();
      action.accessible_name_length = length(action_names.back());
      action.flags = update.open_document_id != 0
          ? PLAINROOT_UI_TREE_ACTION_VISIBLE |
                (update.close_action_enabled
                     ? static_cast<std::uint32_t>(
                           PLAINROOT_UI_TREE_ACTION_ENABLED)
                     : 0U)
          : 0U;
      actions.push_back(action);

      plainroot_ui_tree_node_v1 descriptor{};
      descriptor.struct_size = sizeof(descriptor);
      descriptor.id = node.id;
      descriptor.parent_id = node.parent_id;
      descriptor.sibling_order = node.sibling_order;
      descriptor.label_utf8 = node.name.data();
      descriptor.label_length = length(node.name);
      descriptor.description_utf8 = node.path.data();
      descriptor.description_length = length(node.path);
      descriptor.icon = PLAINROOT_UI_ICON_INSERT_DRIVE_FILE;
      descriptor.enabled = 1;
      descriptor.visible = 1;
      descriptor.selectable = 1;
      descriptor.children_state = PLAINROOT_UI_TREE_CHILDREN_LOADED;
      descriptor.actions = &actions.back();
      descriptor.action_count = 1;
      descriptors.push_back(descriptor);
    }
    if (!descriptors.empty() &&
        plainroot_ui_tree_apply_nodes_v1(folder_tree_, descriptors.data(),
                                         descriptors.size()) ==
            PLAINROOT_UI_RESULT_OK) {
      for (const RowUpdate& update : updates) {
        auto& node = folder_nodes_.at(update.id);
        node.open_document_id = update.open_document_id;
        node.close_action_enabled = update.close_action_enabled;
      }
    }

    std::uint64_t selected = 0;
    if (active_open_document_ != nullptr &&
        active_open_document_->document.has_path()) {
      const auto found = folder_node_ids_by_path_.find(
          active_open_document_->document.path());
      if (found != folder_node_ids_by_path_.end()) {
        auto node = folder_nodes_.find(found->second);
        if (node != folder_nodes_.end() && !node->second.directory) {
          std::uint64_t parent_id = node->second.parent_id;
          while (parent_id != 0) {
            plainroot_ui_tree_node_info_v1 information{};
            information.struct_size = sizeof(information);
            if (plainroot_ui_tree_get_node_info_v1(
                    folder_tree_, parent_id, &information) !=
                PLAINROOT_UI_RESULT_OK)
              break;
            if (!information.expanded)
              (void)plainroot_ui_tree_set_expanded_v1(folder_tree_, parent_id,
                                                     1);
            const auto ancestor = folder_nodes_.find(parent_id);
            parent_id = ancestor == folder_nodes_.end()
                ? 0 : ancestor->second.parent_id;
          }
          plainroot_ui_tree_node_info_v1 information{};
          information.struct_size = sizeof(information);
          if (plainroot_ui_tree_get_node_info_v1(
                  folder_tree_, node->first, &information) ==
                  PLAINROOT_UI_RESULT_OK && information.visible)
            selected = node->first;
        }
      }
    }
    (void)plainroot_ui_tree_set_selected_v1(folder_tree_, selected);
  } catch (...) {
    set_status(_("Unable to list this folder."));
  }
}

}  // namespace plainroot::editor
