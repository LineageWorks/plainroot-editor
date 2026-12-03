#include "editor_ui.hpp"
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
#include "large_document_profile.hpp"
#endif

#include <plainroot/i18n/i18n.h>
#include <plainroot/core/log.hpp>

#include <chrono>
#include <cstdio>
#include <thread>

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
  options.worker_count = 2;
  options.maximum_queued_requests = 64;
  options.maximum_pending_requests = 64;
  // The filesystem executor reserves the read limit plus the copied path.
  options.maximum_pending_bytes =
      Document::kMaximumFileBytes + PLAINROOT_CORE_FS_ASYNC_MAX_PATH_BYTES;
  options.maximum_request_bytes = Document::kMaximumFileBytes;

  application_ = application;
  const auto result = plainroot::core::filesystem::AsyncExecutor::create(
      &options, filesystem_executor_, filesystem_wakeup, this);
  if (result != PLAINROOT_CORE_FS_OK) {
    application_ = nullptr;
    set_error(error, _("Unable to initialize file loading."));
    return false;
  }
  text_analysis_application_ = application;
  if (context_ == nullptr ||
      plainroot_ui_context_set_text_analysis_wakeup_v1(
          context_, text_analysis_wakeup, this) !=
          PLAINROOT_UI_RESULT_OK) {
    (void)filesystem_executor_.close();
    application_ = nullptr;
    text_analysis_application_ = nullptr;
    set_error(error, _("Unable to initialize text layout analysis."));
    return false;
  }

  std::string cache_error;
  const bool draft_store_ready = draft_store_.initialize(
      [this] { post_filesystem_dispatch(); }, &cache_error);
  if (!draft_store_ready) {
    set_status(_("Unable to prepare the draft cache."));
  } else if (!draft_store_.list(&recovery_drafts_, &cache_error)) {
    set_status(_("Unable to read recoverable drafts."));
    recovery_drafts_.clear();
  } else {
    refresh_recovery_drafts();
  }

  std::string session_error;
  if (!session_store_.initialize(&session_error)) {
    (void)plainroot::core::logging::write(
        PLAINROOT_LOG_LEVEL_WARN, "session", session_error);
    return true;
  }
  (void)plainroot_ui_text_area_set_wrap_column_v1(text_area_, session_store_.load_wrap_column());
  bool session_found = false;
  if (!session_store_.load(&restored_session_, &session_found,
                           &session_error)) {
    (void)plainroot::core::logging::write(
        PLAINROOT_LOG_LEVEL_WARN, "session", session_error);
    return true;
  }
  has_restored_session_ = session_found;
  return true;
}

void EditorUi::text_analysis_wakeup(void* user_data) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr || self->text_analysis_application_ == nullptr) return;
  bool expected = false;
  if (!self->text_analysis_dispatch_posted_.compare_exchange_strong(expected,
                                                                     true))
    return;
  if (plainroot_toolkit_application_post_v1(
          self->text_analysis_application_, dispatch_text_analysis, self,
          nullptr) != PLAINROOT_TOOLKIT_RESULT_OK)
    self->text_analysis_dispatch_posted_.store(false);
}

void EditorUi::dispatch_text_analysis(void* user_data) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr) return;
  self->text_analysis_dispatch_posted_.store(false);
  if (self->context_ != nullptr)
    (void)plainroot_ui_context_dispatch_text_analysis_v1(self->context_);
}

void EditorUi::shutdown_file_operations() {
  if (shutting_down_filesystem_.exchange(true)) return;
  for (const auto& opened : open_documents_) {
    if (opened->document.has_path() || opened->draft_id.empty()) continue;
    (void)draft_store_.schedule(opened->draft_id, opened->document.text(), true);
  }
  draft_store_.flush();
  persist_session_state();
  if (application_ != nullptr && window_ != nullptr)
    (void)plainroot_toolkit_window_cancel_file_chooser_v1(window_);
  stop_file_watch();
  if (filesystem_executor_.notification_fd() >= 0) {
    if (open_pending_) (void)open_request_.cancel();
    for (auto& [token, load] : folder_loads_) {
      (void)token;
      (void)load.request.cancel();
    }
    flush_session_state_write();
    const auto close_result = filesystem_executor_.close();
    if (close_result != PLAINROOT_CORE_FS_OK)
      (void)plainroot::core::logging::write(
          PLAINROOT_LOG_LEVEL_WARN, "session",
          "Unable to close the editor filesystem executor cleanly.");
    flush_session_state_write();
    open_request_ = {};
    folder_loads_.clear();
  } else {
    flush_session_state_write();
  }
  draft_store_.shutdown();
  pending_file_chooser_mode_ = 0;
  queued_open_paths_.clear();
  application_ = nullptr;
}

void EditorUi::flush_session_state_write() {
  while (session_save_in_flight_) {
    std::size_t dispatched = 0;
    const auto result = filesystem_executor_.dispatch(0, &dispatched);
    if (result != PLAINROOT_CORE_FS_OK) {
      (void)plainroot::core::logging::write(
          PLAINROOT_LOG_LEVEL_WARN, "session",
          "Unable to dispatch the pending editor session write.");
      return;
    }
    if (dispatched == 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  if (latest_session_snapshot_.empty() ||
      latest_session_snapshot_ == persisted_session_snapshot_)
    return;

  std::string error;
  if (!session_store_.write_encoded(latest_session_snapshot_, &error)) {
    (void)plainroot::core::logging::write(
        PLAINROOT_LOG_LEVEL_WARN, "session", error);
    return;
  }
  persisted_session_snapshot_ = latest_session_snapshot_;
}

void EditorUi::filesystem_wakeup(void* user_data) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self == nullptr) return;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (prototype::large_document_profile_enabled()) {
    const auto wakeup_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
    self->profile_filesystem_wakeup_ns_.store(
        static_cast<std::uint64_t>(wakeup_ns));
  }
#endif
  self->post_filesystem_dispatch();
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

#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  const bool profile_dispatch = prototype::large_document_profile_enabled();
  const auto dispatch_started = profile_dispatch
                                    ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
  if (profile_dispatch) {
    const auto wakeup_ns = self->profile_filesystem_wakeup_ns_.exchange(0);
    if (wakeup_ns != 0) {
      const auto dispatch_ns =
          std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now().time_since_epoch())
              .count();
      const double elapsed_ms = static_cast<double>(dispatch_ns - wakeup_ns) /
                                1000000.0;
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=wakeup-to-main-dispatch elapsed_ms=%.3f\n",
                   elapsed_ms);
    }
  }
#endif
  self->filesystem_dispatch_posted_.store(false);
  if (self->shutting_down_filesystem_.load()) return;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  const auto filesystem_dispatch_started =
      profile_dispatch ? std::chrono::steady_clock::now()
                       : std::chrono::steady_clock::time_point{};
#endif
  (void)self->filesystem_executor_.dispatch();
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  const auto filesystem_dispatch_finished =
      profile_dispatch ? std::chrono::steady_clock::now()
                       : std::chrono::steady_clock::time_point{};
  const auto large_document_dispatch_started = filesystem_dispatch_finished;
#endif
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  self->dispatch_large_document_completions();
  const auto large_document_dispatch_finished =
      profile_dispatch ? std::chrono::steady_clock::now()
                       : std::chrono::steady_clock::time_point{};
#endif
  if (const auto error = self->draft_store_.take_error(); error.has_value()) {
    const std::string_view message(*error);
    self->set_status(
        message == "Unable to remove a saved editor draft."
            ? _("Unable to remove the saved recovery draft.")
            : _("Unable to save the recovery draft."));
  }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (profile_dispatch) {
    const auto dispatch_finished = std::chrono::steady_clock::now();
    const auto elapsed_ms = [](auto start, auto finish) {
      return std::chrono::duration<double, std::milli>(finish - start).count();
    };
    const double total_ms = elapsed_ms(dispatch_started, dispatch_finished);
    if (total_ms >= 2.0) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=ui-completion-dispatch "
                   "total_ms=%.3f filesystem_ms=%.3f "
                   "large_document_ms=%.3f tail_ms=%.3f\n",
                   total_ms,
                   elapsed_ms(filesystem_dispatch_started,
                              filesystem_dispatch_finished),
                   elapsed_ms(large_document_dispatch_started,
                              large_document_dispatch_finished),
                   elapsed_ms(large_document_dispatch_finished,
                              dispatch_finished));
    }
  }
#endif
}

#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
void EditorUi::complete_open_stat(
    plainroot::core::filesystem::AsyncRequest& request,
    plainroot_core_fs_result_v1 result, std::int32_t native_error) {
  (void)native_error;
  if (shutting_down_filesystem_.load()) {
    open_request_ = {};
    return;
  }

  plainroot::core::filesystem::Metadata metadata;
  const auto large_open_limit = prototype::large_document_open_limit_bytes();
  if (result == PLAINROOT_CORE_FS_OK &&
      request.metadata(metadata) == PLAINROOT_CORE_FS_OK &&
      metadata.kind == PLAINROOT_CORE_FS_ENTRY_REGULAR_FILE &&
      metadata.size_bytes >=
          prototype::kLargeDocumentPreviewThresholdBytes &&
      prototype::large_document_path_enabled() &&
      (large_open_limit == 0 || metadata.size_bytes <= large_open_limit)) {
    const std::string path = pending_open_path_;
    const bool replace_active = pending_open_replaces_active_;
    if (document_ != nullptr && text_area_ != nullptr)
      (void)plainroot_ui_widget_set_enabled_v1(
          text_area_, 0);
    open_request_ = {};
    if (start_large_document(path, replace_active)) {
      const bool waiting_for_first_view =
          active_open_document_ != nullptr &&
          active_open_document_->large_document_initial_view_pending;
      if (!waiting_for_first_view) {
        open_pending_ = false;
        pending_open_path_.clear();
        pending_open_is_draft_ = false;
        pending_open_draft_id_.clear();
        pending_open_replaces_active_ = false;
        if (restoring_session_) restore_has_opened_document_ = true;
        update_sidebar_selection();
        open_next_queued_path();
      }
      return;
    }
    if (text_area_ != nullptr)
      (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
  } else {
    open_request_ = {};
  }

  if (active_open_document_ == nullptr)
    set_status(_("Loading file…"));
  submit_open_read();
}
#endif

void EditorUi::submit_open_read() {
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
    pending_open_is_draft_ = false;
    pending_open_draft_id_.clear();
    pending_open_replaces_active_ = false;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    profile_pending_large_open_started_at_.reset();
    profile_pending_large_open_started_monotonic_ns_ = 0;
#endif
    update_sidebar_selection();
    if (text_area_ != nullptr)
      (void)plainroot_ui_widget_set_enabled_v1(
          text_area_, document_ != nullptr ? 1 : 0);
    report_file_error(result, "open", 0);
    open_next_queued_path();
  }
}

void EditorUi::complete_open(
    plainroot::core::filesystem::AsyncRequest& request,
    plainroot_core_fs_result_v1 result, std::int32_t native_error) {
  open_pending_ = false;
  if (!shutting_down_filesystem_.load()) update_sidebar_selection();
  const std::string path = std::move(pending_open_path_);
  pending_open_path_.clear();
  const bool is_draft = pending_open_is_draft_;
  pending_open_is_draft_ = false;
  std::string draft_id = std::move(pending_open_draft_id_);
  pending_open_draft_id_.clear();
  const bool replace_active = pending_open_replaces_active_;
  pending_open_replaces_active_ = false;
  if (text_area_ != nullptr)
    (void)plainroot_ui_widget_set_enabled_v1(
        text_area_, document_ != nullptr ? 1 : 0);

  if (shutting_down_filesystem_.load()) {
    open_request_ = {};
    return;
  }

  Document loaded_document;
  if (result == PLAINROOT_CORE_FS_OK) {
    plainroot::core::filesystem::Buffer contents;
    result = request.take_buffer(contents);
    if (result == PLAINROOT_CORE_FS_OK) {
      result = is_draft
                   ? loaded_document.open_recovered_draft(contents.text())
                   : loaded_document.open_loaded_utf8(path, contents.text(),
                                                      &native_error);
    }
  }

  if (result != PLAINROOT_CORE_FS_OK) {
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    if (!is_draft && result == PLAINROOT_CORE_FS_TOO_LARGE &&
        prototype::large_document_open_limit_override_enabled() &&
        start_large_document(path, replace_active)) {
      profile_pending_large_open_started_at_.reset();
      profile_pending_large_open_started_monotonic_ns_ = 0;
      open_request_ = {};
      open_next_queued_path();
      return;
    }
    profile_pending_large_open_started_at_.reset();
    profile_pending_large_open_started_monotonic_ns_ = 0;
#endif
    if (is_draft)
      set_status(_("Unable to recover this draft."));
    else
      report_file_error(result, "open", native_error);
    open_request_ = {};
    open_next_queued_path();
    return;
  }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  profile_pending_large_open_started_at_.reset();
  profile_pending_large_open_started_monotonic_ns_ = 0;
#endif

  OpenDocument* destination = nullptr;
  try {
    if (replace_active && active_open_document_ != nullptr) {
      destination = active_open_document_;
      destination->document = std::move(loaded_document);
    } else {
      auto opened = std::make_unique<OpenDocument>();
      opened->id = next_open_document_id_++;
      opened->document = std::move(loaded_document);
      destination = opened.get();
      open_documents_.push_back(std::move(opened));
    }
  } catch (...) {
    set_status(_("Unable to open another document."));
    open_request_ = {};
    open_next_queued_path();
    return;
  }

  destination->pending_overwrite_path.clear();
  destination->external_change_detected = false;
  destination->draft_id = is_draft ? std::move(draft_id) : std::string{};
  active_open_document_ = destination;
  if (restoring_session_) restore_has_opened_document_ = true;
  document_ = &destination->document;
  start_file_watch(document_->path());
  sync_text_area();
  if (text_area_ != nullptr)
    (void)plainroot_ui_widget_accessibility_perform_action_v1(
        text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
  set_status(is_draft ? _("Draft recovered.") : _("File opened."));
  open_request_ = {};
  open_next_queued_path();
}

}  // namespace plainroot::editor
