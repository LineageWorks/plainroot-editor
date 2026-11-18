#pragma once

#include "document.hpp"
#include "large_document_source_prototype.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace plainroot::editor::prototype {

inline constexpr std::uint32_t kCaretAffinityLeading = 1;
inline constexpr std::uint32_t kCaretAffinityTrailing = 2;

struct SessionUpdate final {
  bool viewport_changed = false;
  bool viewport_failed = false;
  bool viewport_matches_submitted_edit = false;
  bool operation_finished = false;
  bool operation_succeeded = false;
  bool replace_all_finished = false;
  bool preserve_optimistic_edit = false;
  bool deferred_edit_failed = false;
  bool save_finished = false;
  bool save_conflict = false;
  bool source_changed = false;
  bool stream_finished = false;
  bool stream_succeeded = false;
  bool source_failed = false;
  bool find_finished = false;
  bool find_found = false;
  bool find_match_not_displayable = false;
  CompletionKind operation = CompletionKind::view;
  plainroot_core_fs_result_v1 save_result = PLAINROOT_CORE_FS_NOT_READY;
  std::uint64_t stream_bytes_written = 0;
  std::uint64_t replace_all_match_count = 0;
  SourceError source_error = SourceError::none;
  EditResult edit_result = EditResult::io_error;
};

struct DocumentSelection final {
  std::uint64_t anchor = 0;
  std::uint64_t cursor = 0;
};

struct LineWindowSeekInfo final {
  std::uint64_t line_number = 0;
  std::uint64_t byte_length = 0;
  std::uint64_t cursor_offset = 0;
  std::uint64_t window_offset = 0;
  std::uint64_t window_length = 0;
};

/* UI-thread adapter for a bounded text-area viewport over the worker-owned
 * large-document source. It maps UTF-8 edits in the visible text back to
 * 64-bit document byte ranges and serializes edits with source revisions. */
class LargeDocumentSession final {
public:
  using Wakeup = LargeDocumentSource::Wakeup;
  static constexpr std::uint32_t kViewportLines = 16;
  static constexpr std::size_t kMaximumEditableLineBytes =
      LargeDocumentSource::kMaximumLineBytes;
  static constexpr std::size_t kMaximumViewportTextBytes =
      kViewportLines * kMaximumEditableLineBytes + (kViewportLines - 1);

  LargeDocumentSession(
      std::string path, Wakeup wakeup, void *wakeup_data,
      std::size_t bidi_visual_index_limit_bytes =
          LargeDocumentSource::kDefaultBidiVisualIndexLimitBytes,
      std::shared_ptr<plainroot_render_text_context> shaping_context = {},
      std::string shaping_language = "und",
      std::uint64_t maximum_open_bytes = 0);
  ~LargeDocumentSession() = default;
  LargeDocumentSession(const LargeDocumentSession &) = delete;
  LargeDocumentSession &operator=(const LargeDocumentSession &) = delete;

  bool start();
  void stop();
  bool wait_for_update(std::chrono::milliseconds timeout);
  /* Re-read the current viewport after source metadata becomes available. */
  RequestStatus refresh_view();
  bool take_update(SessionUpdate *update);
  void set_selection(Selection selection,
                     std::uint32_t anchor_affinity = kCaretAffinityLeading,
                     std::uint32_t cursor_affinity = kCaretAffinityLeading);
  std::uint32_t selection_anchor_affinity() const {
    return selection_anchor_affinity_;
  }
  std::uint32_t selection_cursor_affinity() const {
    return selection_cursor_affinity_;
  }
  void clear_document_selection();
  bool document_selection(DocumentSelection *selection) const;
  bool document_selection_is_all() const;
  bool selection_extends_past_viewport() const;
  bool select_all();
  RequestStatus find_next(std::string_view needle,
                          std::size_t from_view_offset);
  RequestStatus replace_all(std::string_view needle,
                            std::string_view replacement);
  bool cancel_find_next();
  RequestStatus navigate_lines(std::int64_t delta);
  RequestStatus extend_selection_lines(std::int64_t delta);
  RequestStatus navigate_to_line(std::uint64_t one_based_line);
  RequestStatus navigate_line_window(std::size_t view_offset, int direction,
                                     bool extend_selection = false);
  RequestStatus navigate_line_window_horizontal(std::size_t view_offset,
                                                bool right, bool fallback_rtl,
                                                bool extend_selection = false);
  RequestStatus navigate_line_window_edge(int direction,
                                          bool extend_selection = false);
  bool line_window_seek_info(LineWindowSeekInfo *info) const;
  RequestStatus seek_line_window(std::uint64_t line_number,
                                 std::uint64_t byte_offset);
  RequestStatus navigate_line_window_boundary(std::size_t view_offset,
                                              bool to_end,
                                              bool extend_selection = false);
  bool paragraph_is_rtl_at(std::size_t view_offset, bool fallback) const;
  bool line_window_active_at(std::size_t view_offset) const;
  RequestStatus replace_view(std::string_view next_text,
                             Selection next_selection);
  /* Replaces the mapped document selection, including a local viewport caret,
   * without expanding the text-area buffer for a large clipboard payload. */
  RequestStatus replace_document_selection(std::string_view inserted);
  RequestStatus undo();
  RequestStatus redo();
  RequestStatus revert();
  RequestStatus save_as(std::string_view path, bool allow_overwrite = false);
  RequestStatus stream_document_selection(int output_fd,
                                          std::uint64_t *byte_length);
  /* Cancel the pending selection stream without closing the document session.
   */
  bool cancel_stream();

  const std::string &viewport_text() const { return viewport_text_; }
  const std::vector<ViewLine> &viewport_lines() const { return lines_; }
  bool viewport_ready() const { return !lines_.empty(); }
  bool viewport_pending() const { return pending_view_id_ != 0; }
  bool source_bidi_refinement_pending() const {
    return source_bidi_refinement_request_id_ != 0;
  }
  bool viewport_editable() const {
    return pending_view_id_ == 0 ||
           (line_window_line_ == 0 && pending_view_append_ &&
            pending_view_anchor_line_ == desired_first_line_ &&
            viewport_first_line_ == desired_first_line_);
  }
  Selection selection() const { return selection_; }
  std::uint64_t first_line() const { return desired_first_line_; }
  std::uint64_t document_id() const { return document_id_; }
  std::uint64_t revision() const { return revision_; }
  const std::string &source_path() const { return source_path_; }
  bool dirty() const { return dirty_; }
  bool operation_pending() const {
    return pending_operation_id_ != 0 || pending_stream_id_ != 0;
  }
  bool replace_all_pending() const { return pending_replace_all_; }
  bool can_accept_view_edits() const {
    return viewport_editable() && pending_stream_id_ == 0 &&
           (pending_operation_id_ == 0 || pending_edit_view_match_);
  }
  bool save_pending() const { return pending_save_id_ != 0; }
  bool stream_pending() const { return pending_stream_id_ != 0; }
  bool search_pending() const {
    return pending_find_id_ != 0 || pending_find_view_;
  }
  bool search_cancellable() const { return pending_find_id_ != 0; }
  SourceProgress progress() const { return source_.progress(); }
  LargeDocumentMemoryProfile memory_profile() const;
  bool try_memory_profile(LargeDocumentMemoryProfile *profile) const;

private:
  void capture_memory_profile(
      std::string_view stage,
      const LargeDocumentMemoryProfile *source_snapshot = nullptr);
  LargeDocumentMemoryProfile
  complete_memory_profile(LargeDocumentMemoryProfile profile) const;
  RequestStatus request_view();
  bool update_viewport(ViewCompletion &completion, bool append);
  bool rebuild_viewport_text();
  RequestStatus request_line_window(
      const ViewLine &line, std::uint64_t requested_offset,
      std::uint64_t selected_document_offset, bool extend_selection,
      int direction, std::size_t view_offset, bool waiting_for_append,
      bool line_window_seek = false,
      std::optional<std::uint32_t> target_cursor_affinity = std::nullopt);
  bool line_window_boundary_is_rtl_at(std::size_t view_offset,
                                      bool fallback_rtl) const;
  std::uint64_t line_for_view_offset(std::size_t view_offset) const;
  bool map_view_offset(std::size_t view_offset,
                       std::uint64_t *document_offset) const;
  bool edit_touches_oversized_placeholder(std::size_t begin,
                                          std::size_t end) const;
  bool map_document_offset(std::uint64_t document_offset,
                           std::size_t *view_offset) const;
  void remember_document_selection_for_view_change();
  static bool compute_edit(std::string_view before, std::string_view after,
                           std::size_t *prefix, std::size_t *removed_end,
                           std::size_t *inserted_end);

  const std::uint64_t document_id_;
  std::string source_path_;
  LargeDocumentSource source_;
  std::vector<ViewLine> lines_;
  std::string viewport_text_;
  std::uint64_t revision_ = 1;
  std::uint64_t pending_history_line_count_ = 0;
  bool pending_history_line_count_exact_ = false;
  std::uint64_t desired_first_line_ = 1;
  std::uint64_t line_window_line_ = 0;
  std::uint64_t line_window_offset_ = 0;
  std::uint64_t viewport_first_line_ = 0;
  std::uint64_t pending_view_id_ = 0;
  std::uint64_t pending_view_anchor_line_ = 0;
  std::uint64_t source_bidi_refinement_request_id_ = 0;
  std::uint64_t source_bidi_refinement_line_ = 0;
  std::uint64_t source_bidi_refinement_window_offset_ = 0;
  std::uint64_t source_bidi_refinement_first_line_ = 0;
  std::uint64_t pending_operation_id_ = 0;
  std::uint64_t pending_save_id_ = 0;
  std::uint64_t pending_stream_id_ = 0;
  std::uint64_t pending_stream_length_ = 0;
  std::uint64_t pending_find_id_ = 0;
  Selection selection_{};
  std::uint32_t selection_anchor_affinity_ = kCaretAffinityLeading;
  std::uint32_t selection_cursor_affinity_ = kCaretAffinityLeading;
  std::uint32_t document_selection_anchor_affinity_ = kCaretAffinityLeading;
  std::uint32_t document_selection_cursor_affinity_ = kCaretAffinityLeading;
  std::uint32_t pending_document_anchor_affinity_ = kCaretAffinityLeading;
  std::uint32_t pending_document_cursor_affinity_ = kCaretAffinityLeading;
  DocumentSelection document_selection_{};
  Selection pending_selection_{};
  std::string pending_edit_view_text_;
  Selection deferred_edit_selection_{};
  std::string deferred_edit_view_text_;
  std::uint64_t deferred_edit_first_line_ = 0;
  bool pending_view_append_ = false;
  bool pending_edit_view_match_ = false;
  bool deferred_edit_view_pending_ = false;
  bool pending_find_view_ = false;
  bool pending_replace_all_ = false;
  bool pending_document_selection_valid_ = false;
  bool document_selection_valid_ = false;
  bool pending_document_range_edit_ = false;
  bool pending_selection_target_valid_ = false;
  int pending_window_selection_step_ = 0;
  bool pending_line_window_seek_ = false;
  std::uint64_t pending_document_anchor_ = 0;
  std::uint64_t pending_document_cursor_ = 0;
  std::uint64_t document_selection_anchor_line_ = 0;
  std::uint64_t document_selection_cursor_line_ = 0;
  std::uint64_t pending_document_anchor_line_ = 0;
  std::uint64_t pending_document_cursor_line_ = 0;
  std::uint64_t pending_selection_target_line_ = 0;
  std::uint64_t pending_selection_target_column_ = 0;
  std::uint64_t pending_find_line_ = 0;
  bool dirty_ = false;
};

} // namespace plainroot::editor::prototype
