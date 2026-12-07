#pragma once

#include "document.hpp"
#include "draft_store.hpp"
#include "open_path_queue.hpp"
#include "session_store.hpp"
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
#include "large_document_session_prototype.hpp"
#include "editor_ui_large_document_save_profile.hpp"
#endif

#include <plainroot/core/filesystem_async.hpp>
#include <plainroot/toolkit/toolkit.h>
#include <plainroot/ui/style.h>
#include <plainroot/ui/tree.h>
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
#include <plainroot/ui/widgets.h>
#include <plainroot/render/text.h>
#endif

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace plainroot::editor {

#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
enum class LargeHistoryProfilePhase { edit, undo, redo };
enum class LargeLineWindowProfilePhase {
  waiting_for_placeholder,
  waiting_for_first_window,
  waiting_for_compositor_key,
  waiting_for_next_window,
  waiting_for_previous_window,
  waiting_for_edit,
  waiting_for_undo,
  waiting_for_redo,
  waiting_for_save,
  waiting_for_conflict,
  waiting_for_overwrite,
  waiting_for_save_probe_report,
  waiting_for_index_completion,
  waiting_for_seek_baseline,
  ready_for_line_seek,
  waiting_for_slider_pointer,
  waiting_for_slider_seek,
  waiting_for_post_edit_source_bidi,
  waiting_for_pointer_caret,
  waiting_for_pointer_drag,
  complete,
  failed,
};
#endif

class EditorUi final {
 public:
  EditorUi() = default;
  ~EditorUi();
  EditorUi(const EditorUi&) = delete;
  EditorUi& operator=(const EditorUi&) = delete;

  bool initialize(const std::string& font_path, const char* language_tag,
                  std::string* error);
  bool initialize_file_operations(
      plainroot_toolkit_application* application, std::string* error);
  void shutdown_file_operations();
  void shutdown_ui_context();
  plainroot_ui_context* context() const { return context_; }
  bool attach_window(plainroot_toolkit_window* window);
  void open_initial_path(const std::string& path);

  static void shortcut_activated(void* user_data,
                                 plainroot_toolkit_application* application,
                                 plainroot_toolkit_window* window,
                                 const char* action_id);
  static void presentation_feedback_received(
      void* user_data, plainroot_toolkit_window* window,
      const plainroot_toolkit_presentation_feedback_v1* feedback);
  static int close_requested(void* user_data,
                             plainroot_toolkit_window* window);

 private:
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  struct LargeDocumentSelectionSyncLifetime final {
    EditorUi *owner = nullptr;
    bool posted = false;
  };

  enum class LargeReplaceState {
    none,
    finding,
    applying,
    awaiting_view,
    replacing_all,
    awaiting_replace_all_view,
  };
#endif

  enum class FileAction {
    none,
    new_document,
    open,
    open_folder,
    reload_from_disk,
    save,
    save_as,
    close,
    exit,
    close_open_document
  };

  struct OpenDocument final {
    OpenDocument() = default;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    ~OpenDocument();
#endif
    std::uint64_t id = 0;
    Document document;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    std::unique_ptr<prototype::LargeDocumentSession> large_document;
    bool large_document_initial_view_pending = false;
    bool pending_large_document_paste = false;
    int pending_large_clipboard_fd = -1;
    std::uint64_t pending_large_clipboard_bytes = 0;
    bool pending_large_clipboard_cut = false;
    bool pending_large_clipboard_cancel_requested = false;
    bool pending_large_clipboard_cut_edit = false;
    bool large_document_line_seek_in_flight = false;
    bool pending_large_document_line_seek = false;
    std::uint64_t pending_large_document_line_seek_line = 0;
    std::uint64_t pending_large_document_line_seek_offset = 0;
    std::optional<std::chrono::steady_clock::time_point>
        profile_first_view_started_at;
    std::uint64_t profile_open_started_monotonic_ns = 0;
    std::uint64_t profile_first_view_presentation_baseline = 0;
    std::uint64_t profile_first_view_synced_monotonic_ns = 0;
    std::uint64_t profile_first_view_source_size_bytes = 0;
    std::uint64_t profile_first_view_line = 0;
    bool profile_first_view_waiting_for_presentation = false;
    std::optional<std::chrono::steady_clock::time_point>
        profile_index_started_at;
    bool profile_index_memory_pending = false;
    bool profile_index_memory_failed = false;
    std::optional<std::chrono::steady_clock::time_point>
        profile_navigation_started_at;
    std::uint64_t profile_navigation_target_line = 0;
    std::optional<std::chrono::steady_clock::time_point>
        profile_edit_started_at;
    std::optional<std::chrono::steady_clock::time_point>
        profile_save_started_at;
    std::uint64_t profile_interaction_target = 0;
    std::uint64_t profile_interaction_completed = 0;
    std::uint64_t profile_interaction_target_line = 0;
    std::uint64_t profile_interaction_target_byte = 0;
    bool profile_interaction_waiting_for_save = false;
    std::string profile_interaction_insert_text;
    bool profile_interaction_started = false;
    bool profile_interaction_action_active = false;
    bool profile_interaction_is_navigation = false;
    bool profile_interaction_view_ready = false;
    bool profile_interaction_operation_ready = false;
    bool profile_interaction_waiting_for_presentation = false;
    std::optional<std::chrono::steady_clock::time_point>
        profile_interaction_started_at;
    std::uint64_t profile_interaction_started_monotonic_ns = 0;
    std::uint64_t profile_interaction_presentation_baseline = 0;
    std::vector<double> profile_interaction_navigation_ms;
    std::vector<double> profile_interaction_edit_ms;
    std::vector<double> profile_interaction_navigation_presented_ms;
    std::vector<double> profile_interaction_edit_presented_ms;
    std::string profile_interaction_expected_view;
    std::uint32_t profile_search_cancel_target = 0;
    std::uint32_t profile_search_cancel_completed = 0;
    bool profile_search_cancel_started = false;
    bool profile_search_cancel_panel_open = false;
    bool profile_search_cancel_in_flight = false;
    bool profile_search_cancel_requested = false;
    bool profile_search_cancel_waiting_for_presentation = false;
    std::optional<std::chrono::steady_clock::time_point>
        profile_search_cancel_requested_at;
    std::uint64_t profile_search_cancel_request_monotonic_ns = 0;
    std::uint64_t profile_search_cancel_ui_completion_monotonic_ns = 0;
    std::uint64_t profile_search_cancel_presentation_baseline = 0;
    std::vector<double> profile_search_cancel_ui_ms;
    std::vector<double> profile_search_cancel_presented_ms;
    std::vector<double> profile_search_cancel_completion_to_presented_ms;
    std::uint32_t profile_history_target = 0;
    std::uint32_t profile_history_completed = 0;
    bool profile_history_mixed_edits = false;
    std::uint64_t profile_history_expected_view_hash = 0;
    std::size_t profile_history_expected_view_bytes = 0;
    std::uint64_t profile_history_expected_source_bytes = 0;
    LargeHistoryProfilePhase profile_history_phase =
        LargeHistoryProfilePhase::edit;
    bool profile_history_started = false;
    bool profile_history_action_active = false;
    bool profile_history_view_ready = false;
    bool profile_history_operation_ready = false;
    bool profile_history_finished = false;
    std::optional<std::chrono::steady_clock::time_point>
        profile_history_phase_started_at;
    bool profile_pending_view_edit_started = false;
    bool profile_line_window_enabled = false;
    bool profile_line_window_seek_enabled = false;
    LargeLineWindowProfilePhase profile_line_window_phase =
        LargeLineWindowProfilePhase::waiting_for_placeholder;
    std::size_t profile_line_window_row_start = 0;
    std::uint32_t profile_line_window_compositor_key = 0;
    std::size_t profile_line_window_expected_cursor = 0;
    std::uint64_t profile_line_window_next_window_document_offset = 0;
    std::uint64_t profile_line_window_expected_insert_offset = 0;
    bool profile_line_window_index_complete_at_first_request = false;
    bool profile_line_window_require_source_bidi = false;
    bool profile_line_window_source_bidi_during_index = false;
    bool profile_line_window_wait_for_post_edit_source_bidi = false;
    bool profile_line_window_wait_for_index = false;
    bool profile_line_window_require_presentations = false;
    bool profile_line_window_compositor_key_input = false;
    bool profile_line_window_presentation_waiting = false;
    bool profile_line_window_presentation_complete = false;
    bool profile_line_window_provisional_presented = false;
    std::uint64_t profile_line_window_presentation_baseline = 0;
    std::uint64_t profile_line_window_action_started_monotonic_ns = 0;
    bool profile_line_window_source_bidi_summary_installed = false;
    bool profile_line_window_source_bidi_presented = false;
    std::uint64_t profile_line_window_source_bidi_sync_monotonic_ns = 0;
    std::uint64_t profile_line_window_source_bidi_frame_baseline = 0;
    bool profile_line_window_visible_reported = false;
    bool profile_line_window_bidi_input_checked = false;
    bool profile_line_window_pointer_caret_dispatched = false;
    bool profile_line_window_pointer_caret_external_ready_reported = false;
    bool profile_line_window_pointer_caret_external_down = false;
    bool profile_line_window_pointer_drag_dispatched = false;
    bool profile_line_window_pointer_drag_external_ready_reported = false;
    bool profile_line_window_pointer_drag_external_down = false;
    bool profile_line_window_pointer_drag_anchor_captured = false;
    bool profile_line_window_slider_pointer_down = false;
    bool profile_line_window_slider_pointer_up = false;
    std::size_t profile_line_window_pointer_previous_local_cursor = 0;
    std::uint64_t profile_line_window_pointer_drag_line = 0;
    std::uint64_t profile_line_window_pointer_drag_document_base = 0;
    std::uint64_t profile_line_window_pointer_drag_anchor = 0;
    std::uint64_t profile_line_window_pointer_drag_previous_window_end = 0;
    std::uint64_t profile_line_window_seek_line = 0;
    std::uint64_t profile_line_window_seek_document_base = 0;
    std::uint64_t profile_line_window_seek_requested_offset = 0;
    std::uint64_t profile_line_window_seek_previous_window_end = 0;
    std::string profile_line_window_original_view;
    std::string profile_line_window_expected_view;
    std::string profile_line_window_save_as_path;
    std::string profile_line_window_presentation_step;
    std::optional<std::chrono::steady_clock::time_point>
        profile_line_window_started_at;
    std::optional<std::chrono::steady_clock::time_point>
        profile_line_window_action_started_at;
    std::optional<std::chrono::steady_clock::time_point>
        profile_line_window_post_edit_source_bidi_started_at;
    bool large_document_restore_focus_after_edit = false;
    bool large_document_restore_focus_after_navigation = false;
    std::uint32_t large_search_progress_percent = 0;
    bool large_search_progress_shown = false;
    bool large_search_cancel_requested = false;
    bool large_search_result_loading = false;
    std::string pending_large_save_path;
    LargeReplaceState large_replace_state = LargeReplaceState::none;
    std::string large_replace_needle;
    std::string large_replace_text;
#endif
    std::string draft_id;
    std::string pending_overwrite_path;
    bool external_change_detected = false;
    bool file_watch_available = true;
  };

  struct FolderNode final {
    std::uint64_t id = 0;
    std::uint64_t parent_id = 0;
    std::uint64_t sibling_order = 0;
    std::string path;
    std::string name;
    bool directory = false;
    std::uint64_t open_document_id = 0;
    bool close_action_enabled = false;
  };

  struct PendingFolderLoad final {
    plainroot::core::filesystem::AsyncRequest request;
    std::uint64_t node_id = 0;
    std::uint64_t request_token = 0;
    std::uint64_t folder_generation = 0;
  };

  using PendingOpen = detail::PendingOpenPath;

  enum class UnsavedChoice { none, save, discard, cancel };

  static void button_activated(void* user_data, plainroot_ui_widget* widget);
  void cancel_large_document_search();
  static void tree_event(void* user_data, plainroot_ui_widget* tree,
                         const plainroot_ui_tree_event_v1* event);
  static void text_changed(void* user_data, plainroot_ui_widget* widget);
  static void text_selection_changed(void* user_data,
                                     plainroot_ui_widget* widget) noexcept;
  static void unsaved_dialog_dismissed(void* user_data, std::uint32_t reason);
  static void file_menu_action_activated(void* user_data,
                                         plainroot_ui_widget* action);
  static void edit_menu_action_activated(void* user_data,
                                         plainroot_ui_widget* action);
  static void file_menu_item_activated(void* user_data,
                                       plainroot_ui_widget* item);

  bool build(std::string* error);
  bool build_welcome_view(std::string* error);
  bool build_file_menu(std::string* error);
  bool build_edit_menu(std::string* error);
  bool build_view_menu(std::string* error);
  bool build_prompt_dialog(std::string* error);
  bool build_find_panel(std::string* error);
  bool build_unsaved_dialog(std::string* error);
  bool append(plainroot_ui_widget* parent, plainroot_ui_widget* child,
              std::string* error);
  void activate_button(plainroot_ui_widget* widget);
  void activate_file_action(FileAction action);
  void perform_file_action(FileAction action);
  void activate_file_menu_item(plainroot_ui_widget* item);
  void toggle_menu(plainroot_ui_widget* menu, plainroot_ui_widget* action,
                   const char* error_message);
  void toggle_floating_mode();
  void load_window_icon();
  void begin_deferred_action(FileAction action);
  void finish_unsaved_dialog(std::uint32_t reason);
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  void discard_stale_large_document();
#endif
  void prompt_overwrite();
  void schedule_highlight();
  void cancel_highlight();
  void apply_highlight();
  void show_markdown_preview();
  void perform_deferred_action();
  void clear_deferred_action();
  void open_path_now(std::string path, bool recovery_draft = false,
                     std::string draft_id = {},
                     bool replace_active = false);
  void handle_shortcut(const char* action_id);
  void set_status(const char* message);
  void update_title();
  void update_status_position();
  void focus_welcome_action();
  void dismiss_find_panel(bool restore_focus = true);
  void sync_text_area();
  bool current_document_dirty() const;
  bool current_document_has_content() const;
  bool current_document_is_large() const;
  bool current_large_document_busy() const;

  void show_go_to_line_prompt();
  void show_value_prompt(bool wrap_column);
  void accept_prompt();
  void show_file_chooser(uint32_t mode);
  void handle_file_chooser_result(
      plainroot_toolkit_file_chooser_result_v1 result,
      const plainroot_toolkit_file_selection_v1* selections,
      uint32_t selection_count);
  static void file_chooser_completed(
      void* user_data, plainroot_toolkit_window* window,
      plainroot_toolkit_file_chooser_result_v1 result,
      const plainroot_toolkit_file_selection_v1* selections,
      uint32_t selection_count, const char* error_message_utf8);
  void submit_open_path(std::string path, bool replace_active = false);
  void submit_open_paths(std::vector<std::string> paths);
  void open_next_queued_path();
  void restore_session();
  void finish_session_restore();
  void persist_session_state();
  bool submit_session_state_snapshot();
  void complete_session_state_write(
      plainroot::core::filesystem::AsyncRequest& request,
      plainroot_core_fs_result_v1 result, std::int32_t native_error);
  void flush_session_state_write();
  void start_folder_listing(std::string path);
  void close_folder();
  void handle_tree_event(const plainroot_ui_tree_event_v1* event);
  void start_folder_children_load(std::uint64_t node_id,
                                  std::uint64_t request_token);
  void complete_folder_children_load(
      std::uint64_t request_token,
      plainroot::core::filesystem::AsyncRequest& request,
      plainroot_core_fs_result_v1 result, std::int32_t native_error);
  void clear_folder_tree();
  void update_folder_tree_rows();
  void clear_recovery_draft_items();
  void refresh_recovery_drafts();
  void update_sidebar_visibility();
  void update_file_navigation_layout(bool has_content);
  bool move_sidebar_to_compact_navigation(bool compact);
  void toggle_file_navigation();
  void show_file_navigation();
  void dismiss_file_navigation(bool immediately = false);
  void close_file_navigation_after_selection(bool focus_editor);
  static void window_resized(
      void* user_data, plainroot_toolkit_window* window,
      const plainroot_toolkit_window_state_v1* state,
      const plainroot_ui_rect_v1* content_bounds);
  static void navigation_sheet_dismissed(void* user_data,
                                         std::uint32_t reason);
  void update_active_draft(bool create_if_empty = false);
  bool checkpoint_active_draft(bool wait_for_write);
  void discard_active_draft();
  void open_recovery_draft_now(std::string id);
  OpenDocument* find_open_document(std::uint64_t id) const;
  OpenDocument* find_open_document_by_path(const std::string& path) const;
  OpenDocument* find_open_document_by_draft(const std::string& id) const;
  bool activate_open_document(std::uint64_t id);
  bool create_open_document();
  void request_close_open_document(std::uint64_t id);
  void close_open_document(std::uint64_t id);
  void clear_open_document_items();
  void refresh_open_documents();
  void update_sidebar_selection();
  void complete_open(
      plainroot::core::filesystem::AsyncRequest& request,
      plainroot_core_fs_result_v1 result, std::int32_t native_error);
  void submit_open_read();
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  void complete_open_stat(
      plainroot::core::filesystem::AsyncRequest& request,
      plainroot_core_fs_result_v1 result, std::int32_t native_error);
  static plainroot_ui_result_v1 large_document_input(
      void *user_data, plainroot_ui_widget *widget,
      const plainroot_ui_event_v1 *event, uint8_t *handled);
  static plainroot_ui_result_v1 large_document_text_input(
      void *user_data, plainroot_ui_widget *widget, const char *utf8,
      uint32_t utf8_length, uint8_t *handled);
  static plainroot_ui_result_v1 large_document_scroll(
      void *user_data, plainroot_ui_widget *widget, float delta_x,
      float delta_y, uint8_t *handled);
  static void large_document_line_seek_changed(
      void *user_data, plainroot_ui_widget *widget);
  static plainroot_ui_result_v1 large_document_line_seek_input(
      void *user_data, plainroot_ui_widget *widget,
      const plainroot_ui_event_v1 *event, uint8_t *handled);
  static void dispatch_large_document_selection_sync(void *user_data);
  static void destroy_large_document_selection_sync(void *user_data);
  void schedule_large_document_selection_sync();
  void sync_large_document_selection_from_widget();
  void sync_large_document_line_seek();
  void flush_large_document_line_seek(OpenDocument &opened);
  void request_large_document_line_seek(double position);
  bool start_large_document(std::string path, bool replace_active);
  void finish_initial_large_document_open();
  void dispatch_large_document_completions();
  bool try_log_large_document_memory_profile(
      std::string_view stage,
      const prototype::LargeDocumentSession& session) const;
  bool queue_large_document_clipboard(bool cut);
  void cancel_large_document_clipboard();
  void update_large_document_clipboard_cancel_control();
  void complete_large_document_clipboard(
      OpenDocument& opened, const prototype::SessionUpdate& update);
  void update_large_document_interaction_profile(
      OpenDocument& opened, prototype::LargeDocumentSession& session,
      const prototype::SessionUpdate* update);
  void update_large_document_history_profile(
      OpenDocument& opened, prototype::LargeDocumentSession& session,
      const prototype::SessionUpdate* update);
  void advance_large_document_history_profile(
      OpenDocument& opened, prototype::LargeDocumentSession& session);
  prototype::RequestStatus queue_large_document_mixed_history_edit(
      OpenDocument& opened, prototype::LargeDocumentSession& session);
  void update_large_document_pending_view_edit_profile(
      OpenDocument& opened, prototype::LargeDocumentSession& session,
      const prototype::SessionUpdate* update);
  void update_large_document_line_window_profile(
      OpenDocument& opened, prototype::LargeDocumentSession& session);
  void update_large_document_line_seek_profile(
      OpenDocument& opened, prototype::LargeDocumentSession& session);
  void update_large_document_pointer_caret_profile(
      OpenDocument& opened, prototype::LargeDocumentSession& session);
  void update_large_document_pointer_drag_profile(
      OpenDocument& opened, prototype::LargeDocumentSession& session);
  void complete_large_document_line_seek_profile(
      OpenDocument& opened, prototype::LargeDocumentSession& session,
      const char* input_name);
  void advance_large_document_interaction_profile(
      OpenDocument& opened, prototype::LargeDocumentSession& session);
  void handle_large_document_presentation_feedback(
      const plainroot_toolkit_presentation_feedback_v1& feedback);
  bool begin_large_document_line_window_presentation(OpenDocument& opened,
                                                     const char* step);
  bool handle_large_document_line_window_presentation_feedback(
      const plainroot_toolkit_presentation_feedback_v1& feedback);
  void update_large_document_search_cancel_profile(
      OpenDocument& opened, prototype::LargeDocumentSession& session,
      const prototype::SessionUpdate* update);
  void advance_large_document_search_cancel_profile(
      OpenDocument& opened, prototype::LargeDocumentSession& session);
  void sync_large_document_text_area(bool sync_text = true);
  bool replace_large_document_selection(std::string_view needle,
                                        std::string_view replacement);
  void restore_large_document_replace_controls(OpenDocument& opened);
  void finish_large_document_replace(OpenDocument& opened, bool success);
  void complete_large_document_save_profile(
      const LargeDocumentSaveResponsivenessProbe::Stats& stats);
  bool save_large_document_to(std::string path, bool allow_overwrite);
  prototype::LargeDocumentSession *active_large_document() const;
#endif
  void post_filesystem_dispatch();
  static void filesystem_wakeup(void* user_data);
  static void dispatch_filesystem_completions(void* user_data);
  static void text_analysis_wakeup(void* user_data);
  static void dispatch_text_analysis(void* user_data);
  void start_file_watch(const std::string& path);
  void stop_file_watch();
  void post_file_watch_event(std::uint32_t events);
  static void dispatch_file_watch_events(void* user_data);
  void dispatch_file_watch_events();
  bool save_to(std::string path, bool overwrite_external);
  void save(bool save_as);
  void report_file_error(plainroot_core_fs_result_v1 result,
                         const char* operation, std::int32_t native_error);

  void show_find_panel();
  void find_next();
  void replace_current();
  void replace_all();
  void go_to_line();

  Document* document_ = nullptr;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  std::shared_ptr<plainroot_render_text_context>
      large_document_shaping_context_;
  std::string large_document_shaping_language_ = "und";
#endif
  std::vector<std::unique_ptr<OpenDocument>> open_documents_;
  OpenDocument* active_open_document_ = nullptr;
  std::uint64_t next_open_document_id_ = 1;
  plainroot_toolkit_application* application_ = nullptr;
  plainroot_toolkit_application* text_analysis_application_ = nullptr;
  std::atomic_bool text_analysis_dispatch_posted_ = false;
  plainroot::core::filesystem::AsyncExecutor filesystem_executor_;
  DraftStore draft_store_;
  SessionStore session_store_;
  plainroot::core::filesystem::AsyncRequest session_save_request_;
  std::string latest_session_snapshot_;
  std::string persisted_session_snapshot_;
  std::string in_flight_session_snapshot_;
  SessionState restored_session_;
  std::optional<SessionDocument> restore_active_document_;
  plainroot::core::filesystem::AsyncRequest open_request_;
  std::unordered_map<std::uint64_t, PendingFolderLoad> folder_loads_;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  std::unique_ptr<LargeDocumentSaveResponsivenessProbe>
      large_document_save_profile_;
#endif
  std::jthread file_watch_thread_;
  int file_watch_stop_fd_ = -1;
  std::atomic_bool filesystem_dispatch_posted_ = false;
  std::atomic<std::uint64_t> profile_filesystem_wakeup_ns_ = 0;
  std::atomic_bool file_watch_dispatch_posted_ = false;
  std::atomic_uint32_t pending_file_watch_events_ = 0;
  std::atomic_bool shutting_down_filesystem_ = false;
  std::string pending_open_path_;
  std::optional<std::chrono::steady_clock::time_point>
      profile_pending_large_open_started_at_;
  std::uint64_t profile_pending_large_open_started_monotonic_ns_ = 0;
  std::string pending_open_draft_id_;
  std::deque<PendingOpen> queued_open_paths_;
  std::string folder_path_;
  std::unordered_map<std::uint64_t, FolderNode> folder_nodes_;
  std::unordered_map<std::string, std::uint64_t> folder_node_ids_by_path_;
  std::uint64_t folder_root_node_id_ = 0;
  std::uint64_t next_folder_node_id_ = 1;
  std::uint64_t folder_generation_ = 0;
  std::uint32_t pending_file_chooser_mode_ = 0;
  bool open_pending_ = false;
  bool session_save_in_flight_ = false;
  bool pending_open_is_draft_ = false;
  bool pending_open_replaces_active_ = false;
  bool has_restored_session_ = false;
  bool restoring_session_ = false;
  bool restore_has_opened_document_ = false;
  bool compact_layout_ = false;
  bool focus_mode_ = false;
  std::uint64_t overwrite_dialog_document_id_ = 0;
  std::string overwrite_dialog_path_;
  bool overwrite_dialog_confirmed_ = false;
  bool sidebar_expanded_ = true;
  bool navigation_sheet_open_ = false;
  bool focus_editor_after_navigation_sheet_close_ = false;
  plainroot_toolkit_window* window_ = nullptr;
  plainroot_ui_context* context_ = nullptr;
  plainroot_toolkit_app_bar* app_bar_ = nullptr;
  std::string hyprctl_;
  plainroot_ui_widget* file_menu_ = nullptr;
  plainroot_ui_widget* edit_menu_ = nullptr;
  plainroot_ui_widget* view_menu_ = nullptr;
  plainroot_ui_widget* file_menu_new_item_ = nullptr;
  plainroot_ui_widget* file_menu_open_item_ = nullptr;
  plainroot_ui_widget* file_menu_open_folder_item_ = nullptr;
  plainroot_ui_widget* file_menu_reload_item_ = nullptr;
  plainroot_ui_widget* file_menu_save_item_ = nullptr;
  plainroot_ui_widget* file_menu_save_as_item_ = nullptr;
  plainroot_ui_widget* file_menu_close_item_ = nullptr;
  plainroot_ui_widget* file_menu_exit_item_ = nullptr;
  plainroot_ui_widget* view_menu_item_ = nullptr;
  plainroot_ui_widget* view_menu_show_line_numbers_item_ = nullptr;
  plainroot_ui_widget* view_menu_hide_line_numbers_item_ = nullptr;
  plainroot_ui_widget* view_menu_wrap_column_item_ = nullptr;
  plainroot_ui_widget* view_menu_focus_item_ = nullptr;
  plainroot_ui_widget* view_menu_highlight_item_ = nullptr;
  plainroot_ui_widget* view_menu_markdown_item_ = nullptr;
  plainroot_ui_widget* markdown_preview_ = nullptr;
  unsigned highlight_source_ = 0;
  bool highlight_enabled_ = false;
  plainroot_ui_widget* editor_area_ = nullptr;
  plainroot_ui_widget* text_area_ = nullptr;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  plainroot_ui_widget* large_document_line_seek_slider_ = nullptr;
  bool syncing_large_document_line_seek_slider_ = false;
  bool large_document_line_seek_pointer_dragging_ = false;
  std::shared_ptr<LargeDocumentSelectionSyncLifetime>
      large_document_selection_sync_lifetime_;
#endif
  plainroot_ui_widget* welcome_view_ = nullptr;
  plainroot_ui_widget* file_navigation_button_ = nullptr;
  plainroot_ui_widget* navigation_sheet_ = nullptr;
  plainroot_ui_widget* navigation_sheet_close_button_ = nullptr;
  plainroot_ui_widget* welcome_open_file_button_ = nullptr;
  plainroot_ui_widget* welcome_new_document_button_ = nullptr;
  plainroot_ui_widget* welcome_open_folder_button_ = nullptr;
  plainroot_ui_widget* open_documents_disclosure_ = nullptr;
  plainroot_ui_widget* open_documents_list_ = nullptr;
  std::vector<plainroot_ui_widget*> open_document_items_;
  std::unordered_map<plainroot_ui_widget*, std::uint64_t>
      open_document_select_ids_;
  std::unordered_map<plainroot_ui_widget*, std::uint64_t>
      open_document_close_ids_;
  plainroot_ui_widget* editor_pane_ = nullptr;
  plainroot_ui_widget* sidebar_slot_ = nullptr;
  plainroot_ui_widget* folder_sidebar_ = nullptr;
  plainroot_ui_widget* sidebar_scroll_content_ = nullptr;
  plainroot_ui_widget* recovery_disclosure_ = nullptr;
  plainroot_ui_widget* recovery_draft_list_ = nullptr;
  plainroot_ui_widget* folder_disclosure_ = nullptr;
  plainroot_ui_widget* folder_close_button_ = nullptr;
  plainroot_ui_widget* folder_heading_ = nullptr;
  plainroot_ui_widget* folder_tree_ = nullptr;
  plainroot_ui_widget* folder_empty_label_ = nullptr;
  std::vector<plainroot_ui_widget*> recovery_draft_items_;
  std::unordered_map<plainroot_ui_widget*, std::string> recovery_draft_ids_;
  std::unordered_map<plainroot_ui_widget*, std::string>
      recovery_draft_close_ids_;
  std::vector<DraftStore::Entry> recovery_drafts_;
  plainroot_ui_widget* status_label_ = nullptr;
  plainroot_ui_widget* cancel_clipboard_button_ = nullptr;
  plainroot_ui_widget* undo_button_ = nullptr;
  plainroot_ui_widget* redo_button_ = nullptr;
  plainroot_ui_widget* find_button_ = nullptr;
  plainroot_ui_widget* go_to_line_button_ = nullptr;
  plainroot_ui_widget* revert_button_ = nullptr;

  plainroot_ui_widget* prompt_dialog_ = nullptr;
  plainroot_ui_widget* prompt_title_ = nullptr;
  plainroot_ui_widget* prompt_field_ = nullptr;
  plainroot_ui_widget* prompt_accept_button_ = nullptr;
  plainroot_ui_widget* prompt_cancel_button_ = nullptr;
  bool prompt_sets_wrap_column_ = false;

  plainroot_ui_widget* unsaved_dialog_ = nullptr;
  plainroot_ui_widget* unsaved_save_button_ = nullptr;
  plainroot_ui_widget* unsaved_discard_button_ = nullptr;
  plainroot_ui_widget* unsaved_cancel_button_ = nullptr;

  plainroot_ui_widget* find_panel_ = nullptr;
  plainroot_ui_widget* find_field_ = nullptr;
  plainroot_ui_widget* replace_field_ = nullptr;
  plainroot_ui_widget* find_next_button_ = nullptr;
  plainroot_ui_widget* replace_current_button_ = nullptr;
  plainroot_ui_widget* replace_all_button_ = nullptr;
  plainroot_ui_widget* find_cancel_search_button_ = nullptr;
  plainroot_ui_widget* find_close_button_ = nullptr;

  std::uint32_t text_direction_ = PLAINROOT_UI_TEXT_LTR;
  std::uint64_t deferred_open_document_id_ = 0;
  FileAction deferred_action_ = FileAction::none;
  UnsavedChoice unsaved_choice_ = UnsavedChoice::none;
  bool resume_deferred_action_after_save_ = false;
  bool resume_deferred_action_after_revert_ = false;
  bool syncing_text_ = false;
};

}  // namespace plainroot::editor
