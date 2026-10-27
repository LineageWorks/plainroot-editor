#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/theme.h>

#include <charconv>
#include <cstring>
#include <string_view>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

std::uint32_t length(const char* text) {
  return static_cast<std::uint32_t>(std::string_view(text).size());
}

}  // namespace

bool EditorUi::build_prompt_dialog(std::string* error) {
  prompt_dialog_ = plainroot_ui_box_create_v1(
      context_, PLAINROOT_UI_AXIS_VERTICAL, 16.0F, 1.0F);
  prompt_title_ = plainroot_ui_label_create_v1(
      context_, _("Open file"), length(_("Open file")),
      PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0.0F);
  const char* placeholder = _("File path");
  prompt_field_ = plainroot_ui_text_field_create_v1(
      context_, "", 0, placeholder, length(placeholder), 4096, 1.0F,
      nullptr, nullptr);
  auto* buttons = plainroot_ui_wrap_create_v1(context_, 8.0F, 8.0F, 0.0F);
  prompt_accept_button_ = plainroot_ui_button_create_v1(
      context_, _("Open"), length(_("Open")), 0.0F,
      button_activated, this);
  prompt_cancel_button_ = plainroot_ui_button_create_v1(
      context_, _("Cancel"), length(_("Cancel")), 0.0F,
      button_activated, this);
  if (prompt_dialog_ == nullptr || prompt_title_ == nullptr ||
      prompt_field_ == nullptr || buttons == nullptr ||
      prompt_accept_button_ == nullptr || prompt_cancel_button_ == nullptr ||
      !append(prompt_dialog_, prompt_title_, error) ||
      !append(prompt_dialog_, prompt_field_, error) ||
      !append(prompt_dialog_, buttons, error) ||
      !append(buttons, prompt_accept_button_, error) ||
      !append(buttons, prompt_cancel_button_, error))
    return false;
  if (plainroot_ui_widget_set_accessible_name_v1(
          prompt_field_, _("File path"), length(_("File path"))) !=
      PLAINROOT_UI_RESULT_OK) {
    if (error != nullptr) *error = _("Unable to create the file prompt.");
    return false;
  }
  (void)plainroot_ui_button_set_style_v1(
      prompt_cancel_button_, PLAINROOT_UI_BUTTON_STYLE_FLAT);
  return true;
}

void EditorUi::show_prompt(PromptKind kind) {
  prompt_kind_ = kind;
  const char* title = kind == PromptKind::open
                          ? _("Open file")
                          : kind == PromptKind::save_as
                                ? _("Save file as")
                                : _("Go to line");
  const char* action = kind == PromptKind::open
                           ? _("Open")
                           : kind == PromptKind::save_as ? _("Save") : _("Go");
  const char* field_name = kind == PromptKind::go_to_line
                               ? _("Line number")
                               : _("File path");
  const std::string initial = kind == PromptKind::go_to_line
                                  ? std::string{}
                                  : document_->path();
  (void)plainroot_ui_widget_set_text_v1(
      prompt_title_, title, static_cast<std::uint32_t>(std::strlen(title)));
  (void)plainroot_ui_widget_set_accessible_name_v1(
      prompt_field_, field_name,
      static_cast<std::uint32_t>(std::strlen(field_name)));
  (void)plainroot_ui_widget_set_text_v1(
      prompt_field_, initial.data(), static_cast<std::uint32_t>(initial.size()));
  (void)plainroot_ui_widget_set_text_v1(
      prompt_accept_button_, action,
      static_cast<std::uint32_t>(std::strlen(action)));
  plainroot_ui_modal_options_v1 options{};
  options.struct_size = sizeof(options);
  options.dismiss_on_escape = 1;
  options.dismiss_on_backdrop = 1;
  options.width = 480.0F;
  if (plainroot_ui_context_show_modal_v1(
          context_, prompt_dialog_, &options, nullptr, nullptr) !=
      PLAINROOT_UI_RESULT_OK) {
    prompt_kind_ = PromptKind::none;
    set_status(_("Unable to open the requested prompt."));
  }
}

void EditorUi::accept_prompt() {
  const char* utf8 = nullptr;
  std::uint32_t utf8_length = 0;
  if (plainroot_ui_text_field_get_text_v1(
          prompt_field_, &utf8, &utf8_length) != PLAINROOT_UI_RESULT_OK) {
    set_status(_("Unable to read the prompt value."));
    return;
  }
  const std::string value(utf8, utf8_length);
  const PromptKind kind = prompt_kind_;
  prompt_kind_ = PromptKind::none;
  (void)plainroot_ui_context_dismiss_modal_v1(context_);
  if (kind == PromptKind::open) {
    submit_open_path(value);
  } else if (kind == PromptKind::save_as) {
    save_to(value, false);
  } else if (kind == PromptKind::go_to_line) {
    std::size_t requested_line = 0;
    const auto [end, parse_error] = std::from_chars(
        value.data(), value.data() + value.size(), requested_line);
    if (parse_error != std::errc{} || end != value.data() + value.size() ||
        requested_line == 0) {
      set_status(_("Enter a positive line number."));
      return;
    }
    std::size_t offset = 0;
    if (!document_->line_start(requested_line, &offset)) {
      set_status(_("That line is outside the document."));
      return;
    }
    const Selection selection{offset, offset};
    document_->set_selection(selection);
    (void)plainroot_ui_text_area_set_selection_v1(
        text_area_, selection.anchor, selection.cursor);
    update_status_position();
    set_status(_("Moved to the requested line."));
  }
}

void EditorUi::save(bool save_as) {
  if (save_as) {
    show_prompt(PromptKind::save_as);
    return;
  }
  if (!pending_overwrite_path_.empty()) {
    const std::string path = pending_overwrite_path_;
    save_to(path, true);
    return;
  }
  if (!document_->has_path()) {
    show_prompt(PromptKind::save_as);
    return;
  }
  save_to(document_->path(), false);
}

void EditorUi::submit_open_path(std::string path) {
  if (open_pending_) return;
  if (document_->dirty()) {
    set_status(_("Save or revert this document before opening another."));
    return;
  }
  if (path.empty()) {
    set_status(_("Enter a file path."));
    return;
  }
  stop_file_watch();
  pending_open_path_ = std::move(path);
  open_pending_ = true;
  if (text_area_ != nullptr)
    (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
  set_status(_("Loading file…"));
  const auto result = filesystem_executor_.read_utf8(
      pending_open_path_, open_request_, {},
      [this](plainroot::core::filesystem::AsyncRequest& request,
             plainroot_core_fs_result_v1 completion_result,
             std::int32_t native_error) {
        complete_open(request, completion_result, native_error);
      });
  if (result != PLAINROOT_CORE_FS_OK) {
    open_pending_ = false;
    pending_open_path_.clear();
    if (text_area_ != nullptr)
      (void)plainroot_ui_widget_set_enabled_v1(text_area_, 1);
    start_file_watch(document_->path());
    report_file_error(result, "open");
  }
}

void EditorUi::save_to(std::string path, bool overwrite_external) {
  if (path.empty()) {
    set_status(_("Enter a file path."));
    return;
  }
  stop_file_watch();
  const auto result = document_->save(path, overwrite_external);
  if (result == PLAINROOT_CORE_FS_BUSY && !overwrite_external) {
    external_change_detected_ = true;
    start_file_watch(document_->path());
    pending_overwrite_path_ = std::move(path);
    update_title();
    set_status(_("File changed on disk. Press Overwrite to replace it."));
    return;
  }
  if (result == PLAINROOT_CORE_FS_COMMITTED_NOT_DURABLE) {
    external_change_detected_ = false;
    start_file_watch(document_->path());
    pending_overwrite_path_.clear();
    update_title();
    set_status(_("File was saved, but disk durability could not be confirmed."));
    return;
  }
  if (result != PLAINROOT_CORE_FS_OK) {
    start_file_watch(document_->path());
    report_file_error(result, "save");
    return;
  }
  pending_overwrite_path_.clear();
  external_change_detected_ = false;
  start_file_watch(document_->path());
  update_title();
  set_status(_("File saved."));
}

void EditorUi::report_file_error(plainroot_core_fs_result_v1 result,
                                 const char* operation) {
  const bool opening = std::string_view(operation) == "open";
  switch (result) {
    case PLAINROOT_CORE_FS_NOT_FOUND:
      set_status(_("File not found."));
      break;
    case PLAINROOT_CORE_FS_PERMISSION_DENIED:
      set_status(_("Permission denied while accessing the file."));
      break;
    case PLAINROOT_CORE_FS_INVALID_UTF8:
      set_status(_("This file is not valid UTF-8 text."));
      break;
    case PLAINROOT_CORE_FS_TOO_LARGE:
      set_status(_("Files larger than 64 MiB are not supported yet."));
      break;
    case PLAINROOT_CORE_FS_INVALID_ARGUMENT:
      set_status(_("This file contains unsupported binary data."));
      break;
    case PLAINROOT_CORE_FS_IS_DIRECTORY:
      set_status(_("A directory cannot be opened as a text document."));
      break;
    case PLAINROOT_CORE_FS_SYMLINK_REJECTED:
      set_status(_("Saving through a symbolic link is not supported."));
      break;
    default:
      set_status(opening ? _("Unable to open this file.")
                         : _("Unable to save this file."));
      break;
  }
}

}  // namespace plainroot::editor
