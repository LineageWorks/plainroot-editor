#pragma once

#include <plainroot/core/filesystem.h>
#include <plainroot/core/stream.hpp>
#include <plainroot/render/text_bidi_source_prototype.h>

#include "large_document_paragraph_summary.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace plainroot::editor::prototype {

enum class SourceError {
  none,
  open_failed,
  io_error,
  invalid_text,
  result_too_large,
  out_of_memory,
  out_of_range,
  source_changed,
  index_budget_exceeded,
  stale_revision,
  cancelled,
};

enum class EditResult {
  applied,
  not_ready,
  stale_revision,
  invalid_range,
  invalid_text,
  limit_exceeded,
  no_undo,
  no_redo,
  out_of_memory,
  io_error,
};

struct EditCompletion final {
  EditResult result = EditResult::io_error;
  std::uint64_t document_revision = 0;
  std::uint64_t document_bytes = 0;
  std::uint64_t line_count = 0;
  std::uint64_t change_offset = 0;
  std::uint64_t removed_bytes = 0;
  std::uint64_t inserted_bytes = 0;
  std::uint64_t match_count = 0;
  bool line_count_exact = false;
  bool undoable = false;
  bool no_op = false;
  bool reset_selection = false;
};

enum class RequestStatus {
  queued,
  invalid_argument,
  queue_full,
  out_of_memory,
  io_error,
  stopped,
  source_failed,
  index_pending,
};

enum class CompletionKind {
  view,
  source_bidi_refinement,
  source_bidi_visual_index,
  find_next,
  edit,
  undo,
  redo,
  revert,
  save_as,
  stream_range,
};

struct LargeDocumentStreamSink final {
  explicit LargeDocumentStreamSink(int descriptor) : fd(descriptor) {}
  ~LargeDocumentStreamSink();
  LargeDocumentStreamSink(const LargeDocumentStreamSink &) = delete;
  LargeDocumentStreamSink &operator=(const LargeDocumentStreamSink &) = delete;

  int fd = -1;
  std::atomic_bool cancelled = false;
};

struct SourceBidiNavigationRun final {
  std::uint64_t window_byte_start = 0;
  std::uint64_t window_byte_end = 0;
  plainroot_render_text_bidi_source_global_visual_run_v1 current{};
  plainroot_render_text_bidi_source_global_visual_run_v1 previous{};
  plainroot_render_text_bidi_source_global_visual_run_v1 next{};
  bool has_previous = false;
  bool has_next = false;
};

struct ViewLine final {
  std::uint64_t line_number = 0;
  std::uint64_t document_byte_offset = 0;
  std::uint64_t byte_length = 0;
  bool oversized = false;
  std::string utf8;
  bool windowed = false;
  std::uint64_t window_offset = 0;
  ParagraphSummary paragraph_summary;
  std::string shaping_context_utf8;
  std::uint32_t shaping_context_item_offset = 0;
  bool shaping_context_is_complete_paragraph = false;
  bool source_bidi_window_resolved = false;
  bool source_bidi_analysis_cancelled = false;
  std::uint32_t source_bidi_paragraph_level = 0;
  bool source_bidi_has_preceding_level = false;
  std::uint32_t source_bidi_preceding_resolved_level = 0;
  bool source_bidi_has_following_level = false;
  std::uint32_t source_bidi_following_resolved_level = 0;
  std::vector<plainroot_render_text_bidi_source_visual_run_v1>
      source_bidi_visual_runs;
  bool source_bidi_global_navigation_resolved = false;
  std::uint32_t source_bidi_global_navigation_status =
      PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_INVALID_REQUEST;
  bool source_bidi_global_navigation_terminal() const noexcept {
    return source_bidi_window_resolved &&
           !source_bidi_global_navigation_resolved &&
           source_bidi_global_navigation_status !=
               PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_IN_PROGRESS;
  }
  std::vector<SourceBidiNavigationRun> source_bidi_navigation_runs;
};

/* Retained large-document model and viewport capacities. This excludes
 * transient worker, toolkit, graphics, and allocator overhead. */
struct LargeDocumentMemoryProfile final {
  std::size_t path_string_capacity_bytes = 0;
  std::size_t sparse_index_capacity_bytes = 0;
  std::size_t inserted_text_capacity_bytes = 0;
  std::size_t piece_descriptor_capacity_bytes = 0;
  std::size_t history_capacity_bytes = 0;
  std::size_t viewport_line_storage_capacity_bytes = 0;
  std::size_t viewport_bidi_run_capacity_bytes = 0;
  std::size_t viewport_bidi_navigation_capacity_bytes = 0;
  std::size_t viewport_line_text_capacity_bytes = 0;
  std::size_t viewport_shaping_context_capacity_bytes = 0;
  std::size_t viewport_text_capacity_bytes = 0;
  std::size_t pending_edit_text_capacity_bytes = 0;
  std::size_t bidi_analysis_capacity_bytes = 0;
  std::size_t bidi_visual_index_capacity_bytes = 0;

  std::size_t total_capacity_bytes() const {
    return path_string_capacity_bytes + sparse_index_capacity_bytes +
           inserted_text_capacity_bytes + piece_descriptor_capacity_bytes +
           history_capacity_bytes + viewport_line_storage_capacity_bytes +
           viewport_bidi_run_capacity_bytes +
           viewport_bidi_navigation_capacity_bytes +
           viewport_line_text_capacity_bytes +
           viewport_shaping_context_capacity_bytes +
           viewport_text_capacity_bytes + pending_edit_text_capacity_bytes +
           bidi_analysis_capacity_bytes + bidi_visual_index_capacity_bytes;
  }
};

struct ViewCompletion final {
  CompletionKind kind = CompletionKind::view;
  std::uint64_t request_id = 0;
  std::uint64_t document_revision = 0;
  std::uint64_t first_line = 0;
  std::chrono::steady_clock::time_point profile_queued_at{};
  std::chrono::steady_clock::time_point profile_request_started_at{};
  std::chrono::steady_clock::time_point profile_worker_started_at{};
  std::chrono::steady_clock::time_point profile_document_lock_acquired_at{};
  std::chrono::steady_clock::time_point profile_worker_completed_at{};
  EditCompletion edit;
  std::uint64_t known_line_starts = 1;
  std::uint64_t indexed_line_starts = 1;
  bool line_count_exact = false;
  bool index_complete = false;
  bool range_complete = false;
  bool save_committed = false;
  bool save_conflict = false;
  bool source_changed = false;
  bool viewport_included = false;
  bool source_bidi_refinement_pending = false;
  bool source_bidi_visual_index_pending = false;
  bool match_found = false;
  std::uint64_t match_start = 0;
  std::uint64_t match_end = 0;
  std::uint64_t match_line = 0;
  std::uint64_t search_bytes_scanned = 0;
  std::uint64_t stream_bytes_written = 0;
  plainroot_core_fs_result_v1 save_result = PLAINROOT_CORE_FS_NOT_READY;
  LargeDocumentMemoryProfile source_memory_profile;
  bool source_memory_profile_valid = false;
  SourceError error = SourceError::none;
  std::int32_t native_error = 0;
  std::vector<ViewLine> lines;
};

struct SourceProgress final {
  std::uint64_t document_revision = 1;
  std::uint64_t bytes_scanned = 0;
  std::uint64_t last_edit_reindex_bytes = 0;
  std::uint64_t source_size_bytes = 0;
  std::uint64_t known_line_starts = 1;
  std::uint64_t indexed_line_starts = 1;
  std::uint64_t oversized_line_count = 0;
  std::uint64_t search_bytes_scanned = 0;
  std::uint64_t search_bytes_total = 0;
  std::size_t sparse_index_bytes = 0;
  bool search_active = false;
  bool size_known = false;
  bool line_count_exact = false;
  bool index_complete = false;
  bool failed = false;
  SourceError error = SourceError::none;
  std::int32_t native_error = 0;
};

/* Private development prototype. One worker owns the Reader and serializes
 * scanning, seeking, and viewport reads. Returned lines own at most the
 * requested bounded byte budget. */
class LargeDocumentSource final {
public:
  static constexpr std::uint32_t kMaximumRequestLines = 64;
  static constexpr std::size_t kMaximumLineBytes = 6 * 1024;
  static constexpr std::size_t kMaximumResultBytes = 512 * 1024;
  static constexpr std::size_t kMaximumEditBytes = 1024 * 1024;
  static constexpr std::size_t kMaximumSearchBytes = 4096;
  static constexpr std::size_t kDefaultBidiVisualIndexLimitBytes =
      48 * 1024 * 1024;

  using Wakeup = void (*)(void *user_data);

  explicit LargeDocumentSource(
      std::string path, Wakeup wakeup = nullptr, void *wakeup_data = nullptr,
      std::size_t bidi_visual_index_limit_bytes =
          kDefaultBidiVisualIndexLimitBytes,
      std::shared_ptr<plainroot_render_text_context> shaping_context = {},
      std::string shaping_language = "und",
      std::uint64_t maximum_open_bytes = 0);
  ~LargeDocumentSource();

  LargeDocumentSource(const LargeDocumentSource &) = delete;
  LargeDocumentSource &operator=(const LargeDocumentSource &) = delete;

  bool start();
  RequestStatus request_lines(std::uint64_t first_line,
                              std::uint32_t line_count,
                              std::uint64_t document_revision,
                              std::uint64_t *request_id);
  RequestStatus request_line_window(std::uint64_t first_line,
                                    std::uint32_t line_count,
                                    std::uint64_t line_number,
                                    std::uint64_t window_offset,
                                    std::uint64_t document_revision,
                                    std::uint64_t *request_id);
  RequestStatus request_find_next(std::string_view needle,
                                  std::uint64_t from_offset,
                                  std::uint64_t from_line,
                                  std::uint64_t document_revision,
                                  std::uint64_t *request_id);
  RequestStatus request_replace_all(std::string_view needle,
                                    std::string_view replacement,
                                    std::uint64_t document_revision,
                                    std::uint64_t viewport_first_line,
                                    std::uint32_t viewport_line_count,
                                    std::uint64_t *request_id);
  bool cancel_find_next(std::uint64_t request_id);
  /* Cancel a queued or active range stream; its completion reports progress. */
  bool cancel_stream(std::uint64_t request_id);
  RequestStatus request_replace(std::uint64_t offset,
                                std::uint64_t remove_bytes,
                                std::string_view inserted,
                                std::uint64_t expected_revision,
                                std::uint64_t *request_id,
                                std::uint64_t viewport_first_line = 0,
                                std::uint32_t viewport_line_count = 0,
                                std::uint64_t viewport_window_line = 0,
                                std::uint64_t viewport_window_offset = 0);
  RequestStatus request_undo(std::uint64_t expected_revision,
                             std::uint64_t *request_id);
  RequestStatus request_redo(std::uint64_t expected_revision,
                             std::uint64_t *request_id);
  RequestStatus request_revert(std::uint64_t expected_revision,
                               std::uint64_t *request_id);
  /* The caller sets allow_overwrite only after an explicit user confirmation.
   * The source rejects changed save targets by default. */
  RequestStatus request_save_as(std::string_view path,
                                std::uint64_t expected_revision,
                                bool allow_overwrite,
                                std::uint64_t *request_id);
  /* Streams a revision-checked byte range to a duplicated seekable fd using
   * bounded memory. The caller retains ownership of output_fd and can cancel
   * the request by its returned request_id. */
  RequestStatus request_stream_range(std::uint64_t offset, std::uint64_t length,
                                     std::uint64_t expected_revision,
                                     int output_fd, std::uint64_t *request_id);
  bool take_completion(ViewCompletion *completion);
  bool wait_for_completion(std::chrono::milliseconds timeout);
  bool wait_for_index(std::chrono::milliseconds timeout);
  SourceProgress progress() const;
  /* Lets the cancellation test supersede a request only after work starts. */
  std::uint64_t active_bidi_request_id() const noexcept {
    return bidi_active_request_id_.load(std::memory_order_acquire);
  }
  /* Snapshot source-owned capacities without racing the worker. */
  LargeDocumentMemoryProfile memory_profile() const;
  /* Returns immediately when the worker owns document state. */
  bool try_memory_profile(LargeDocumentMemoryProfile *profile) const;
  void stop();

private:
  struct Anchor final {
    std::uint64_t line_number = 0;
    std::uint64_t byte_offset = 0;
  };

  struct OversizedLine final {
    std::uint64_t line_number = 0;
    std::uint64_t byte_offset = 0;
    std::uint64_t byte_length = 0;
    std::uint64_t next_byte_offset = 0;
    ParagraphSummary paragraph_summary;
  };

  enum class OversizedEditPlan {
    none,
    flat_content,
    indexed_flat_content,
    partial_flat_content,
    split_content,
    merge_content,
    unsupported,
  };

  struct Request final {
    enum class Kind {
      view,
      source_bidi_refinement,
      source_bidi_visual_index,
      find_next,
      replace_all,
      replace,
      undo,
      redo,
      revert,
      save_as,
      stream_range,
    };
    Kind kind = Kind::view;
    std::uint64_t request_id = 0;
    std::uint64_t document_revision = 0;
    bool allow_overwrite = false;
    std::uint64_t first_line = 0;
    std::uint32_t line_count = 0;
    std::uint64_t window_line = 0;
    std::uint64_t window_offset = 0;
    std::uint64_t offset = 0;
    std::uint64_t remove_bytes = 0;
    std::uint64_t range_length = 0;
    std::optional<ViewLine> source_bidi_line;
    std::string inserted;
    std::string search_text;
    std::uint64_t search_from = 0;
    std::uint64_t search_from_line = 1;
    std::string save_path;
    std::shared_ptr<LargeDocumentStreamSink> stream_sink;
    std::chrono::steady_clock::time_point profile_queued_at{};
    std::chrono::steady_clock::time_point profile_request_started_at{};
    std::chrono::steady_clock::time_point profile_worker_started_at{};
  };

  struct LatestWindowRequest final {
    std::uint64_t document_revision = 0;
    std::uint64_t first_line = 0;
    std::uint32_t line_count = 0;
    std::uint64_t window_line = 0;
    std::uint64_t window_offset = 0;
  };

  SourceError process_replace_request(const Request &request,
                                      ViewCompletion *completion);
  SourceError process_replace_all_request(const Request &request,
                                          ViewCompletion *completion);
  void worker_main();
  RequestStatus queue_request(Request request, std::uint64_t *request_id);
  bool open_source();
  bool scan_chunk();
  SourceError repair_index_after_edit(const EditCompletion &change);
  bool partial_current_line_edit_range_supported(
      std::uint64_t offset, std::uint64_t remove_bytes,
      const SourceProgress &previous) const;
  SourceError repair_partial_current_line_edit(const EditCompletion &change,
                                               std::string_view inserted,
                                               const SourceProgress &previous);
  SourceError repair_flat_oversized_line_edit(const OversizedLine &line,
                                              const EditCompletion &change,
                                              std::string_view inserted = {});
  SourceError repair_indexed_flat_oversized_line_edit(
      const OversizedLine &line, const EditCompletion &change,
      std::string_view inserted, const SourceProgress &previous);
  SourceError repair_split_oversized_line_edit(const OversizedLine &line,
                                               const EditCompletion &change,
                                               std::string_view inserted);
  SourceError repair_merged_oversized_line_edit(const OversizedLine &line,
                                                const EditCompletion &change);
  SourceError
  repair_oversized_line_history_edit(const EditCompletion &change,
                                     const SourceProgress &previous);
  OversizedEditPlan
  plan_oversized_line_history_edit(const EditCompletion &change,
                                   const SourceProgress &previous,
                                   OversizedLine *line) const;
  SourceError restart_partial_index_after_edit(const EditCompletion &change,
                                               const SourceProgress &previous);
  SourceError reset_index_after_revert();
  OversizedEditPlan plan_oversized_line_edit(std::uint64_t offset,
                                             std::uint64_t remove_bytes,
                                             std::string_view inserted,
                                             OversizedLine *line) const;
  SourceError read_original(std::uint64_t byte_offset,
                            std::span<char> destination,
                            std::size_t *bytes_read,
                            std::int32_t *native_error);
  void begin_line(std::uint64_t byte_offset);
  bool finish_line(std::uint64_t byte_end_offset,
                   std::uint64_t next_byte_offset);
  bool reserve_anchor_capacity();
  bool reserve_oversized_line_capacity();
  std::size_t index_storage_bytes() const;
  /* Requires document_state_mutex_ to be held by the caller. */
  LargeDocumentMemoryProfile memory_profile_while_locked() const;
  SourceError read_view(Request &request, ViewCompletion *completion);
  bool resolve_source_bidi_window(ViewLine *line, std::uint64_t request_id,
                                  bool *cancelled, bool *pending,
                                  bool *visual_index_pending);
  bool advance_source_bidi_visual_index(bool *pending);
  bool attach_source_bidi_navigation(ViewLine *line);
  void clear_bidi_analysis_cache() noexcept;
  static std::uint32_t
  bidi_source_read_at(void *user_data, std::uint64_t identity,
                      std::uint64_t revision, std::uint64_t byte_offset,
                      char *destination, std::size_t requested_bytes,
                      std::size_t *bytes_read) noexcept;
  SourceError find_next(const Request &request, ViewCompletion *completion);
  SourceError save_snapshot(const Request &request, ViewCompletion *completion);
  SourceError stream_range(const Request &request, ViewCompletion *completion);
  SourceError read_line(std::uint64_t byte_offset, std::string *line,
                        std::uint64_t *next_byte_offset,
                        std::uint64_t *line_byte_length, bool *oversized,
                        bool *line_complete, std::int32_t *native_error,
                        bool retain_text);
  SourceError
  read_line_window(std::uint64_t line_start, std::uint64_t line_length,
                   bool line_length_known, std::uint64_t requested_offset,
                   const ParagraphSummary *paragraph_summary, std::string *text,
                   std::string *shaping_context,
                   std::uint32_t *shaping_context_item_offset,
                   bool *shaping_context_is_complete_paragraph,
                   std::uint64_t *actual_offset, std::int32_t *native_error);
  bool seek_absolute(std::uint64_t byte_offset, std::int32_t *native_error);
  void publish_failure(SourceError error, std::int32_t native_error);
  void complete_request(ViewCompletion completion);
  void notify_wakeup();

  const std::string path_;
  const std::uint64_t maximum_open_bytes_;
  std::shared_ptr<plainroot_render_text_context> shaping_context_;
  const std::string shaping_language_;
  Wakeup wakeup_ = nullptr;
  void *wakeup_data_ = nullptr;
  mutable std::mutex mutex_;
  mutable std::mutex document_state_mutex_;
  std::condition_variable condition_;
  std::deque<Request> requests_;
  std::deque<ViewCompletion> completions_;
  LatestWindowRequest latest_window_request_;
  bool latest_window_request_valid_ = false;
  std::vector<Anchor> anchors_;
  std::vector<OversizedLine> oversized_lines_;
  plainroot::core::stream::Reader reader_;
  std::thread worker_;
  SourceProgress progress_;
  std::uint64_t scan_offset_ = 0;
  std::uint64_t current_line_start_ = 0;
  ParagraphSummaryBuilder current_line_summary_builder_;
  std::uint64_t original_byte_offset_ = 0;
  std::uint64_t original_document_bytes_ = 0;
  plainroot::core::stream::FileVersion original_file_version_{};
  plainroot::core::stream::FileVersion saved_file_version_{};
  std::string saved_path_;
  bool file_version_known_ = false;
  bool saved_file_version_known_ = false;
  std::uint64_t next_line_number_ = 1;
  std::uint64_t carriage_return_offset_ = 0;
  std::uint32_t utf8_codepoint_ = 0;
  std::uint32_t utf8_minimum_ = 0;
  std::uint8_t utf8_remaining_ = 0;
  std::uint64_t next_request_id_ = 1;
  std::size_t outstanding_requests_ = 0;
  std::uint64_t active_find_request_id_ = 0;
  std::uint64_t active_stream_request_id_ = 0;
  std::shared_ptr<LargeDocumentStreamSink> active_stream_sink_;
  plainroot_render_text_bidi_source_analysis_v1 *bidi_cache_analysis_ = nullptr;
  std::uint64_t bidi_cache_revision_ = 0;
  std::uint64_t bidi_cache_line_number_ = 0;
  std::uint64_t bidi_cache_line_offset_ = 0;
  std::uint64_t bidi_cache_line_length_ = 0;
  std::uint32_t bidi_cache_paragraph_direction_ = 0;
  std::size_t bidi_cache_capacity_bytes_ = 0;
  bool bidi_cache_index_reported_ = false;
  plainroot_render_text_bidi_source_visual_index_v1 *bidi_cache_visual_index_ =
      nullptr;
  std::size_t bidi_cache_visual_index_capacity_bytes_ = 0;
  std::size_t bidi_visual_index_limit_bytes_ =
      kDefaultBidiVisualIndexLimitBytes;
  bool bidi_cache_visual_index_task_queued_ = false;
  bool bidi_cache_visual_index_reported_ = false;
  std::uint64_t bidi_visual_profile_slices_ = 0;
  std::uint64_t bidi_visual_profile_wall_ns_ = 0;
  std::uint64_t bidi_visual_profile_cpu_ns_ = 0;
  std::uint64_t bidi_visual_profile_queue_wait_ns_ = 0;
  std::uint64_t bidi_visual_profile_max_slice_wall_ns_ = 0;
  std::uint64_t bidi_visual_profile_max_slice_cpu_ns_ = 0;
  std::uint64_t bidi_visual_profile_max_queue_wait_ns_ = 0;
  std::chrono::steady_clock::time_point bidi_visual_profile_started_at_{};
  std::uint64_t bidi_profile_slices_ = 0;
  std::uint64_t bidi_profile_analysis_wall_ns_ = 0;
  std::uint64_t bidi_profile_analysis_cpu_ns_ = 0;
  std::uint64_t bidi_profile_queue_wait_ns_ = 0;
  std::uint64_t bidi_profile_max_slice_wall_ns_ = 0;
  std::uint64_t bidi_profile_max_slice_cpu_ns_ = 0;
  std::uint64_t bidi_profile_max_queue_wait_ns_ = 0;
  std::uint64_t bidi_profile_source_bytes_scanned_ = 0;
  std::uint64_t bidi_profile_source_bytes_read_ = 0;
  std::uint64_t bidi_profile_index_capacity_bytes_ = 0;
  std::chrono::steady_clock::time_point bidi_profile_started_at_{};
  bool bidi_profile_analysis_complete_ = false;
  bool bidi_profile_reported_ = false;
  std::atomic<std::uint64_t> bidi_active_request_id_ = 0;
  std::atomic<std::uint64_t> latest_request_id_ = 0;
  std::uint64_t document_revision_ = 1;
  bool pending_carriage_return_ = false;
  bool cancel_active_find_ = false;
  bool scan_failed_ = false;
  bool started_ = false;
  bool stop_requested_ = false;
  bool worker_done_ = false;
  std::unique_ptr<class LargeDocumentPieceTable> editable_;
};

const char *source_error_name(SourceError error);
const char *edit_result_name(EditResult result);

} // namespace plainroot::editor::prototype
