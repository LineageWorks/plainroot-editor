#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

void set_error(std::string* error, const char* message) {
  if (error != nullptr) *error = message;
}

}  // namespace

bool EditorUi::initialize_file_operations(
    plainroot_toolkit_application* application, std::string* error) {
  if (application == nullptr) {
    set_error(error, _("Unable to initialize file loading."));
    return false;
  }

  plainroot_core_fs_async_executor_options_v1 options{};
  options.struct_size = sizeof(options);
  options.worker_count = 1;
  options.maximum_queued_requests = 1;
  options.maximum_pending_requests = 1;
  // The filesystem executor reserves the read limit plus the copied path.
  options.maximum_pending_bytes =
      Document::kMaximumFileBytes + PLAINROOT_CORE_FS_ASYNC_MAX_PATH_BYTES;
  options.maximum_request_bytes = Document::kMaximumFileBytes;

  application_ = application;
  const auto result = plainroot::core::filesystem::AsyncExecutor::create(
      &options, filesystem_executor_, filesystem_wakeup, this);
  if (result == PLAINROOT_CORE_FS_OK) return true;

  application_ = nullptr;
  set_error(error, _("Unable to initialize file loading."));
  return false;
}

void EditorUi::shutdown_file_operations() {
  shutting_down_filesystem_.store(true);
  if (window_ != nullptr)
    (void)plainroot_toolkit_window_cancel_file_chooser_v1(window_);
  stop_file_watch();
  if (filesystem_executor_.notification_fd() >= 0) {
    if (open_pending_) (void)open_request_.cancel();
    if (folder_listing_pending_) (void)folder_list_request_.cancel();
    (void)filesystem_executor_.close();
    open_request_ = {};
    folder_list_request_ = {};
  }
  pending_file_chooser_mode_ = 0;
  folder_listing_pending_ = false;
  pending_folder_path_.clear();
  application_ = nullptr;
}

void EditorUi::filesystem_wakeup(void* user_data) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr) self->post_filesystem_dispatch();
}

void EditorUi::post_filesystem_dispatch() {
  if (application_ == nullptr || shutting_down_filesystem_.load()) return;

  bool expected = false;
  if (!filesystem_dispatch_posted_.compare_exchange_strong(expected, true))
    return;

  if (plainroot_toolkit_application_post_v1(
          application_, dispatch_filesystem_completions, this, nullptr) !=
      PLAINROOT_TOOLKIT_RESULT_OK)
    filesystem_dispatch_posted_.store(false);
}

void EditorUi::dispatch_filesystem_completions(void* user_data) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr) return;

  self->filesystem_dispatch_posted_.store(false);
  if (self->shutting_down_filesystem_.load()) return;
  (void)self->filesystem_executor_.dispatch();
}

void EditorUi::complete_open(
    plainroot::core::filesystem::AsyncRequest& request,
    plainroot_core_fs_result_v1 result, std::int32_t native_error) {
  (void)native_error;
  open_pending_ = false;
  const std::string path = std::move(pending_open_path_);
  pending_open_path_.clear();
  if (text_area_ != nullptr)
    (void)plainroot_ui_widget_set_enabled_v1(text_area_, 1);

  if (shutting_down_filesystem_.load()) {
    open_request_ = {};
    return;
  }

  if (result == PLAINROOT_CORE_FS_OK) {
    plainroot::core::filesystem::Buffer contents;
    result = request.take_buffer(contents);
    if (result == PLAINROOT_CORE_FS_OK)
      result = document_->open_loaded_utf8(path, contents.text());
  }

  if (result != PLAINROOT_CORE_FS_OK) {
    start_file_watch(document_->path());
    report_file_error(result, "open");
    open_request_ = {};
    return;
  }

  pending_overwrite_path_.clear();
  external_change_detected_ = false;
  start_file_watch(document_->path());
  sync_text_area();
  set_status(_("File opened."));
  open_request_ = {};
}

}  // namespace plainroot::editor
