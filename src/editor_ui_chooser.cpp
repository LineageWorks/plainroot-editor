#include "editor_ui.hpp"

#include <plainroot/core/log.hpp>
#include <plainroot/i18n/i18n.h>

#include <filesystem>
#include <string_view>
#include <utility>
#include <vector>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

std::uint32_t length(const char* text) {
  return static_cast<std::uint32_t>(std::string_view(text).size());
}

std::string document_parent(const Document* document) {
  if (document == nullptr || !document->has_path()) return {};
  std::error_code error;
  auto path = std::filesystem::path(document->path()).parent_path();
  if (!path.is_absolute()) path = std::filesystem::absolute(path, error);
  return error ? std::string{} : path.native();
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

} // namespace

void EditorUi::show_file_chooser(std::uint32_t mode) {
  if (window_ == nullptr || application_ == nullptr) {
    set_status(_("The file chooser is not available."));
    return;
  }
  const char* title = mode == PLAINROOT_TOOLKIT_FILE_CHOOSER_OPEN_FILES
                          ? _("Open file")
                          : mode == PLAINROOT_TOOLKIT_FILE_CHOOSER_SELECT_FOLDER
                                ? _("Open Folder")
                                : _("Save file as");
  const char* accept = mode == PLAINROOT_TOOLKIT_FILE_CHOOSER_SAVE_FILE
                           ? _("Save")
                           : mode == PLAINROOT_TOOLKIT_FILE_CHOOSER_SELECT_FOLDER
                                 ? _("Select")
                                 : _("Open");

  static const char* const text_patterns[] = {
      "*.txt", "*.md", "*.c", "*.h", "*.cpp", "*.hpp", "*.lua"};
  static const char* const all_patterns[] = {"*"};
  plainroot_toolkit_file_chooser_filter_v1 filters[2]{};
  if (mode != PLAINROOT_TOOLKIT_FILE_CHOOSER_SELECT_FOLDER) {
    filters[0].struct_size = sizeof(filters[0]);
    filters[0].name_utf8 = _("Text files");
    filters[0].name_length = length(filters[0].name_utf8);
    filters[0].patterns_utf8 = text_patterns;
    filters[0].pattern_count = sizeof(text_patterns) / sizeof(text_patterns[0]);
    filters[1].struct_size = sizeof(filters[1]);
    filters[1].name_utf8 = _("All files");
    filters[1].name_length = length(filters[1].name_utf8);
    filters[1].patterns_utf8 = all_patterns;
    filters[1].pattern_count = 1;
  }

  std::string initial_folder = folder_path_.empty()
                                   ? document_parent(document_)
                                   : folder_path_;
  std::string suggested_name;
  if (mode == PLAINROOT_TOOLKIT_FILE_CHOOSER_SAVE_FILE &&
      document_ != nullptr && document_->has_path())
    suggested_name = std::filesystem::path(document_->path()).filename().native();
  if (!valid_utf8(suggested_name)) suggested_name.clear();

  plainroot_toolkit_file_chooser_options_v1 options{};
  options.struct_size = sizeof(options);
  options.mode = mode;
  options.title_utf8 = title;
  options.title_length = length(title);
  options.accept_label_utf8 = accept;
  options.accept_label_length = length(accept);
  options.initial_folder_bytes = initial_folder.empty()
                                     ? nullptr
                                     : initial_folder.data();
  options.initial_folder_length =
      static_cast<std::uint32_t>(initial_folder.size());
  if (!suggested_name.empty()) {
    options.suggested_name_utf8 = suggested_name.data();
    options.suggested_name_length =
        static_cast<std::uint32_t>(suggested_name.size());
  }
  options.filters = mode == PLAINROOT_TOOLKIT_FILE_CHOOSER_SELECT_FOLDER
                        ? nullptr
                        : filters;
  options.filter_count =
      mode == PLAINROOT_TOOLKIT_FILE_CHOOSER_SELECT_FOLDER ? 0U : 2U;
  options.allow_multiple =
      mode == PLAINROOT_TOOLKIT_FILE_CHOOSER_OPEN_FILES ? 1U : 0U;

  const auto result = plainroot_toolkit_window_show_file_chooser_v1(
      window_, &options, file_chooser_completed, this);
  if (result == PLAINROOT_TOOLKIT_RESULT_OK)
    pending_file_chooser_mode_ = mode;
  else {
    pending_file_chooser_mode_ = 0;
    set_status(_("Unable to open the file chooser."));
  }
}

void EditorUi::file_chooser_completed(
    void* user_data, plainroot_toolkit_window*,
    plainroot_toolkit_file_chooser_result_v1 result,
    const plainroot_toolkit_file_selection_v1* selections,
    std::uint32_t selection_count, const char* error_message_utf8) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr || self->shutting_down_filesystem_.load()) return;
  if (result == PLAINROOT_TOOLKIT_FILE_CHOOSER_FAILED) {
    const std::string_view detail =
        error_message_utf8 == nullptr || *error_message_utf8 == '\0'
            ? std::string_view("The toolkit returned no error details.")
            : std::string_view(error_message_utf8);
    (void)plainroot::core::logging::write(
        PLAINROOT_LOG_LEVEL_ERROR, "file_chooser", detail);
  }
  self->handle_file_chooser_result(result, selections, selection_count);
}

void EditorUi::handle_file_chooser_result(
    plainroot_toolkit_file_chooser_result_v1 result,
    const plainroot_toolkit_file_selection_v1* selections,
    std::uint32_t selection_count) {
  const std::uint32_t mode = pending_file_chooser_mode_;
  pending_file_chooser_mode_ = 0;
  const bool resume_after_save =
      mode == PLAINROOT_TOOLKIT_FILE_CHOOSER_SAVE_FILE &&
      resume_deferred_action_after_save_;
  if (resume_after_save) resume_deferred_action_after_save_ = false;
  if (result == PLAINROOT_TOOLKIT_FILE_CHOOSER_CANCELLED) {
    if (resume_after_save) clear_deferred_action();
    return;
  }
  if (result != PLAINROOT_TOOLKIT_FILE_CHOOSER_ACCEPTED ||
      selections == nullptr || selection_count == 0U ||
      (mode != PLAINROOT_TOOLKIT_FILE_CHOOSER_OPEN_FILES &&
       selection_count != 1U)) {
    set_status(_("The file chooser could not complete the request."));
    if (resume_after_save) clear_deferred_action();
    return;
  }

  if (mode == PLAINROOT_TOOLKIT_FILE_CHOOSER_OPEN_FILES) {
    try {
      std::vector<std::string> paths;
      paths.reserve(selection_count);
      for (std::uint32_t index = 0; index < selection_count; ++index) {
        const auto& selection = selections[index];
        if (selection.local_path_bytes == nullptr ||
            selection.local_path_length == 0U) {
          set_status(_("This location is not available as a local file."));
          return;
        }
        paths.emplace_back(selection.local_path_bytes,
                           selection.local_path_length);
        if (paths.back().empty()) {
          set_status(_("The file chooser returned an invalid location."));
          return;
        }
      }
      submit_open_paths(std::move(paths));
    } catch (...) {
      set_status(_("Unable to open another document."));
    }
    return;
  }

  const auto& selection = selections[0];
  if (selection.local_path_bytes == nullptr ||
      selection.local_path_length == 0U) {
    set_status(_("This location is not available as a local file."));
    if (resume_after_save) clear_deferred_action();
    return;
  }
  std::string path(selection.local_path_bytes,
                   selection.local_path_length);
  if (path.empty()) {
    set_status(_("The file chooser returned an invalid location."));
    if (resume_after_save) clear_deferred_action();
    return;
  }
  if (mode == PLAINROOT_TOOLKIT_FILE_CHOOSER_SELECT_FOLDER) {
    start_folder_listing(std::move(path));
    return;
  }
  if (mode == PLAINROOT_TOOLKIT_FILE_CHOOSER_SAVE_FILE) {
    // A successful SaveFile response means the chooser has already obtained
    // the user's overwrite confirmation for an existing destination.
    const bool saved = save_to(std::move(path), true);
    if (resume_after_save) {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
      if (saved && active_large_document() != nullptr) {
        // The streaming write completes asynchronously. The completion path
        // resumes the deferred close, reload, or exit after durable commit.
      } else
#endif
      if (saved)
        perform_deferred_action();
      else
        clear_deferred_action();
    }
    return;
  }
  submit_open_path(std::move(path));
}

} // namespace plainroot::editor
