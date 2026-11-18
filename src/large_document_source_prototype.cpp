#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"
#include "large_document_profile.hpp"
#include "large_document_source_internal.hpp"

#include <algorithm>
#include <limits>
#include <thread>
#include <utility>

namespace plainroot::editor::prototype {
using detail::add_would_overflow;
using detail::kMaximumOutstandingRequests;
using detail::scanned_current_line_bytes;

namespace {
bool trace_index_slices() {
  static const bool enabled = [] {
    const char *value =
        std::getenv("PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_INDEX_SLICES");
    return value != nullptr && std::string_view(value) == "1";
  }();
  return enabled;
}
} // namespace

LargeDocumentSource::LargeDocumentSource(
    std::string path, Wakeup wakeup, void *wakeup_data,
    std::size_t bidi_visual_index_limit_bytes,
    std::shared_ptr<plainroot_render_text_context> shaping_context,
    std::string shaping_language)
    : path_(std::move(path)), shaping_context_(std::move(shaping_context)),
      shaping_language_(std::move(shaping_language)), wakeup_(wakeup),
      wakeup_data_(wakeup_data),
      bidi_visual_index_limit_bytes_(bidi_visual_index_limit_bytes) {}

LargeDocumentSource::~LargeDocumentSource() {
  stop();
  clear_bidi_analysis_cache();
}

bool LargeDocumentSource::start() {
  std::lock_guard lock(mutex_);
  if (started_ || path_.empty())
    return false;
  started_ = true;
  try {
    worker_ = std::thread(&LargeDocumentSource::worker_main, this);
    return true;
  } catch (...) {
    started_ = false;
    worker_done_ = true;
    progress_.failed = true;
    progress_.error = SourceError::io_error;
    condition_.notify_all();
    return false;
  }
}

RequestStatus LargeDocumentSource::request_lines(
    std::uint64_t first_line, std::uint32_t line_count,
    std::uint64_t document_revision, std::uint64_t *request_id) {
  if (request_id != nullptr)
    *request_id = 0;
  if (request_id == nullptr || first_line == 0 || line_count == 0 ||
      line_count > kMaximumRequestLines ||
      add_would_overflow(first_line, line_count - 1))
    return RequestStatus::invalid_argument;

  Request request;
  request.kind = Request::Kind::view;
  request.document_revision = document_revision;
  request.first_line = first_line;
  request.line_count = line_count;
  return queue_request(std::move(request), request_id);
}

RequestStatus LargeDocumentSource::request_line_window(
    std::uint64_t first_line, std::uint32_t line_count,
    std::uint64_t line_number, std::uint64_t window_offset,
    std::uint64_t document_revision, std::uint64_t *request_id) {
  if (request_id != nullptr)
    *request_id = 0;
  if (request_id == nullptr || line_number < first_line || line_count == 0 ||
      line_count > kMaximumRequestLines ||
      add_would_overflow(first_line, line_count - 1) ||
      line_number > first_line + line_count - 1)
    return RequestStatus::invalid_argument;

  Request request;
  request.kind = Request::Kind::view;
  request.document_revision = document_revision;
  request.first_line = first_line;
  request.line_count = line_count;
  request.window_line = line_number;
  request.window_offset = window_offset;
  return queue_request(std::move(request), request_id);
}

RequestStatus LargeDocumentSource::request_find_next(
    std::string_view needle, std::uint64_t from_offset, std::uint64_t from_line,
    std::uint64_t document_revision, std::uint64_t *request_id) {
  if (request_id != nullptr)
    *request_id = 0;
  if (request_id == nullptr || needle.empty() || from_line == 0 ||
      needle.size() > kMaximumSearchBytes ||
      needle.find('\0') != std::string_view::npos ||
      needle.find('\n') != std::string_view::npos ||
      needle.find('\r') != std::string_view::npos ||
      !LargeDocumentPieceTable::valid_utf8(needle))
    return RequestStatus::invalid_argument;

  Request request;
  request.kind = Request::Kind::find_next;
  request.document_revision = document_revision;
  request.search_from = from_offset;
  request.search_from_line = from_line;
  try {
    request.search_text.assign(needle);
  } catch (...) {
    return RequestStatus::out_of_memory;
  }
  return queue_request(std::move(request), request_id);
}

RequestStatus LargeDocumentSource::request_replace_all(
    std::string_view needle, std::string_view replacement,
    std::uint64_t document_revision, std::uint64_t viewport_first_line,
    std::uint32_t viewport_line_count, std::uint64_t *request_id) {
  if (request_id != nullptr)
    *request_id = 0;
  if (request_id == nullptr || needle.empty() ||
      needle.size() > kMaximumSearchBytes ||
      replacement.size() > LargeDocumentPieceTable::kMaximumEditBytes ||
      needle.find('\0') != std::string_view::npos ||
      needle.find('\n') != std::string_view::npos ||
      needle.find('\r') != std::string_view::npos ||
      replacement.find('\0') != std::string_view::npos ||
      replacement.find('\n') != std::string_view::npos ||
      replacement.find('\r') != std::string_view::npos ||
      !LargeDocumentPieceTable::valid_utf8(needle) ||
      !LargeDocumentPieceTable::valid_utf8(replacement) ||
      viewport_first_line != 1 || viewport_line_count == 0 ||
      viewport_line_count > kMaximumRequestLines)
    return RequestStatus::invalid_argument;

  Request request;
  request.kind = Request::Kind::replace_all;
  request.document_revision = document_revision;
  request.first_line = viewport_first_line;
  request.line_count = viewport_line_count;
  try {
    request.search_text.assign(needle);
    request.inserted.assign(replacement);
  } catch (...) {
    return RequestStatus::out_of_memory;
  }
  return queue_request(std::move(request), request_id);
}

RequestStatus LargeDocumentSource::request_replace(
    std::uint64_t offset, std::uint64_t remove_bytes, std::string_view inserted,
    std::uint64_t expected_revision, std::uint64_t *request_id,
    std::uint64_t viewport_first_line, std::uint32_t viewport_line_count,
    std::uint64_t viewport_window_line, std::uint64_t viewport_window_offset) {
  if (request_id != nullptr)
    *request_id = 0;
  if (request_id == nullptr || inserted.size() > kMaximumEditBytes)
    return RequestStatus::invalid_argument;
  if ((viewport_first_line == 0) != (viewport_line_count == 0) ||
      viewport_line_count > kMaximumRequestLines ||
      (viewport_line_count != 0 &&
       add_would_overflow(viewport_first_line, viewport_line_count - 1)))
    return RequestStatus::invalid_argument;
  if (viewport_window_line != 0 &&
      (viewport_first_line == 0 || viewport_window_line < viewport_first_line ||
       viewport_window_line > viewport_first_line + viewport_line_count - 1))
    return RequestStatus::invalid_argument;
  Request request;
  request.kind = Request::Kind::replace;
  request.document_revision = expected_revision;
  request.first_line = viewport_first_line;
  request.line_count = viewport_line_count;
  request.window_line = viewport_window_line;
  request.window_offset = viewport_window_offset;
  request.offset = offset;
  request.remove_bytes = remove_bytes;
  try {
    request.inserted.assign(inserted);
  } catch (...) {
    return RequestStatus::out_of_memory;
  }
  return queue_request(std::move(request), request_id);
}

RequestStatus LargeDocumentSource::request_undo(std::uint64_t expected_revision,
                                                std::uint64_t *request_id) {
  if (request_id != nullptr)
    *request_id = 0;
  if (request_id == nullptr)
    return RequestStatus::invalid_argument;
  Request request;
  request.kind = Request::Kind::undo;
  request.document_revision = expected_revision;
  return queue_request(std::move(request), request_id);
}

RequestStatus LargeDocumentSource::request_redo(std::uint64_t expected_revision,
                                                std::uint64_t *request_id) {
  if (request_id != nullptr)
    *request_id = 0;
  if (request_id == nullptr)
    return RequestStatus::invalid_argument;
  Request request;
  request.kind = Request::Kind::redo;
  request.document_revision = expected_revision;
  return queue_request(std::move(request), request_id);
}

RequestStatus
LargeDocumentSource::request_revert(std::uint64_t expected_revision,
                                    std::uint64_t *request_id) {
  if (request_id != nullptr)
    *request_id = 0;
  if (request_id == nullptr)
    return RequestStatus::invalid_argument;
  Request request;
  request.kind = Request::Kind::revert;
  request.document_revision = expected_revision;
  return queue_request(std::move(request), request_id);
}

RequestStatus LargeDocumentSource::queue_request(Request request,
                                                 std::uint64_t *request_id) {
  if (request_id == nullptr)
    return RequestStatus::invalid_argument;
  std::lock_guard lock(mutex_);
  if (!started_ || stop_requested_)
    return RequestStatus::stopped;
  if (worker_done_ || progress_.failed)
    return RequestStatus::source_failed;
  if (outstanding_requests_ >= kMaximumOutstandingRequests)
    return RequestStatus::queue_full;
  if (next_request_id_ == std::numeric_limits<std::uint64_t>::max())
    return RequestStatus::invalid_argument;

  if (large_document_profile_enabled()) {
    request.profile_queued_at = std::chrono::steady_clock::now();
    request.profile_request_started_at = request.profile_queued_at;
  }
  const std::uint64_t id = next_request_id_;
  const bool replaces_latest_window_request =
      request.kind == Request::Kind::view;
  const bool is_window_request = request.window_line != 0;
  const LatestWindowRequest latest_window_request{
      request.document_revision, request.first_line, request.line_count,
      request.window_line, request.window_offset};
  request.request_id = id;
  try {
    requests_.push_back(std::move(request));
  } catch (...) {
    return RequestStatus::out_of_memory;
  }
  if (replaces_latest_window_request && is_window_request &&
      trace_index_slices() && large_document_profile_enabled()) {
    const auto &queued = requests_.back();
    const auto queued_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               queued.profile_queued_at.time_since_epoch())
                               .count();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=window-queued request=%llu "
                 "steady_ns=%lld line=%llu offset=%llu indexed_starts=%llu "
                 "scanned_bytes=%llu index_complete=%u\n",
                 static_cast<unsigned long long>(id),
                 static_cast<long long>(queued_ns),
                 static_cast<unsigned long long>(queued.window_line),
                 static_cast<unsigned long long>(queued.window_offset),
                 static_cast<unsigned long long>(progress_.indexed_line_starts),
                 static_cast<unsigned long long>(progress_.bytes_scanned),
                 static_cast<unsigned>(progress_.index_complete));
  }
  if (replaces_latest_window_request) {
    latest_window_request_valid_ = is_window_request;
    if (latest_window_request_valid_)
      latest_window_request_ = latest_window_request;
  }
  latest_request_id_.store(id, std::memory_order_release);
  ++next_request_id_;
  ++outstanding_requests_;
  *request_id = id;
  condition_.notify_all();
  return RequestStatus::queued;
}

bool LargeDocumentSource::take_completion(ViewCompletion *completion) {
  if (completion == nullptr)
    return false;
  std::lock_guard lock(mutex_);
  if (completions_.empty())
    return false;
  *completion = std::move(completions_.front());
  completions_.pop_front();
  if (outstanding_requests_ > 0)
    --outstanding_requests_;
  condition_.notify_all();
  return true;
}

bool LargeDocumentSource::wait_for_completion(
    std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex_);
  condition_.wait_for(lock, timeout, [this] {
    return !completions_.empty() || worker_done_ || stop_requested_;
  });
  return !completions_.empty();
}

bool LargeDocumentSource::wait_for_index(std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex_);
  condition_.wait_for(lock, timeout, [this] {
    return progress_.index_complete || progress_.failed || stop_requested_;
  });
  return progress_.index_complete || progress_.failed;
}

SourceProgress LargeDocumentSource::progress() const {
  std::lock_guard lock(mutex_);
  return progress_;
}

void LargeDocumentSource::stop() {
  {
    std::lock_guard lock(mutex_);
    if (!started_)
      return;
    stop_requested_ = true;
    latest_request_id_.store(0, std::memory_order_release);
    latest_window_request_valid_ = false;
    if (active_stream_sink_ != nullptr)
      active_stream_sink_->cancelled.store(true, std::memory_order_release);
    requests_.clear();
    completions_.clear();
    outstanding_requests_ = 0;
  }
  condition_.notify_all();
  if (worker_.joinable())
    worker_.join();
  std::lock_guard lock(mutex_);
  worker_done_ = true;
}

void LargeDocumentSource::worker_main() {
  if (!open_source())
    return;

  constexpr std::uint64_t kScanProfileReportBytes = 16ULL * 1024ULL * 1024ULL;
  const bool profile_scan = large_document_profile_enabled();
  const bool profile_scan_slices = profile_scan && trace_index_slices();
  std::uint64_t scan_profile_lock_wait_ns = 0;
  std::uint64_t scan_profile_wall_ns = 0;
  std::uint64_t scan_profile_cpu_ns = 0;
  std::uint64_t scan_profile_chunks = 0;
  std::uint64_t scan_profile_reported_bytes = 0;

  while (true) {
    Request request;
    bool have_request = false;
    bool should_scan = false;
    {
      std::unique_lock lock(mutex_);
      condition_.wait(lock, [this] {
        return stop_requested_ || worker_done_ || !requests_.empty() ||
               (!progress_.index_complete && !progress_.failed);
      });
      if (stop_requested_ || worker_done_)
        break;

      const auto request_ready = [this](const Request &candidate) {
        if (candidate.kind == Request::Kind::source_bidi_visual_index)
          return true;
        if (candidate.kind == Request::Kind::source_bidi_refinement &&
            latest_request_id_.load(std::memory_order_acquire) !=
                candidate.request_id)
          return true;
        if (candidate.kind == Request::Kind::view ||
            candidate.kind == Request::Kind::source_bidi_refinement) {
          const bool current_row_is_placeholder =
              scan_offset_ >= current_line_start_ &&
              scan_offset_ - current_line_start_ > kMaximumLineBytes &&
              utf8_remaining_ == 0;
          const std::uint64_t scanned_current_line = scanned_current_line_bytes(
              scan_offset_, current_line_start_, pending_carriage_return_,
              utf8_remaining_);
          const std::uint64_t completed_line_count =
              next_line_number_ == 0 ? 0 : next_line_number_ - 1;
          if (candidate.window_line != 0) {
            return progress_.index_complete
                       ? candidate.window_line <= progress_.known_line_starts
                       : candidate.window_line <= completed_line_count ||
                             (candidate.window_line == next_line_number_ &&
                              current_row_is_placeholder &&
                              candidate.window_offset < scanned_current_line);
          }
          return candidate.document_revision != document_revision_ ||
                 candidate.first_line <= completed_line_count ||
                 (candidate.first_line == next_line_number_ &&
                  current_row_is_placeholder) ||
                 progress_.index_complete;
        }
        if (candidate.kind == Request::Kind::replace) {
          const bool within_scanned_bytes =
              candidate.offset <= progress_.bytes_scanned &&
              candidate.remove_bytes <=
                  progress_.bytes_scanned - candidate.offset;
          const std::uint64_t end =
              within_scanned_bytes ? candidate.offset + candidate.remove_bytes
                                   : 0;
          return progress_.size_known && within_scanned_bytes &&
                 (end < progress_.bytes_scanned || progress_.line_count_exact);
        }
        if (candidate.kind == Request::Kind::find_next)
          return progress_.size_known;
        if (candidate.kind == Request::Kind::stream_range)
          return progress_.size_known;
        if (candidate.kind == Request::Kind::save_as)
          return progress_.size_known;
        if (candidate.kind == Request::Kind::revert)
          return true;
        if (candidate.kind == Request::Kind::undo ||
            candidate.kind == Request::Kind::redo)
          return progress_.size_known;
        return progress_.line_count_exact;
      };

      auto selected = requests_.begin();
      while (selected != requests_.end() && !request_ready(*selected) &&
             (selected->kind == Request::Kind::view ||
              selected->kind == Request::Kind::source_bidi_refinement))
        ++selected;
      if (selected != requests_.end() && request_ready(*selected)) {
        request = std::move(*selected);
        requests_.erase(selected);
        if (request.kind == Request::Kind::stream_range) {
          active_stream_sink_ = request.stream_sink;
          active_stream_request_id_ = request.request_id;
        }
        if (large_document_profile_enabled()) {
          request.profile_worker_started_at = std::chrono::steady_clock::now();
          if (request.profile_request_started_at.time_since_epoch().count() ==
              0)
            request.profile_request_started_at = request.profile_queued_at;
          if (request.kind == Request::Kind::source_bidi_visual_index) {
            if (bidi_visual_profile_started_at_.time_since_epoch().count() == 0)
              bidi_visual_profile_started_at_ =
                  request.profile_request_started_at;
            if (request.profile_queued_at.time_since_epoch().count() != 0 &&
                request.profile_worker_started_at >=
                    request.profile_queued_at) {
              const auto queue_wait_ns = static_cast<std::uint64_t>(
                  std::chrono::duration_cast<std::chrono::nanoseconds>(
                      request.profile_worker_started_at -
                      request.profile_queued_at)
                      .count());
              bidi_visual_profile_queue_wait_ns_ += queue_wait_ns;
              bidi_visual_profile_max_queue_wait_ns_ = std::max(
                  bidi_visual_profile_max_queue_wait_ns_, queue_wait_ns);
            }
          }
        }
        if (request.kind == Request::Kind::find_next ||
            request.kind == Request::Kind::replace_all) {
          active_find_request_id_ = request.request_id;
          cancel_active_find_ = false;
          progress_.search_active = true;
          progress_.search_bytes_scanned = 0;
          progress_.search_bytes_total = 0;
        }
        have_request = true;
      } else if (!progress_.index_complete) {
        should_scan = true;
      }
    }

    if (have_request) {
      std::unique_lock state_lock(document_state_mutex_);
      ViewCompletion completion;
      if (large_document_profile_enabled())
        completion.profile_document_lock_acquired_at =
            std::chrono::steady_clock::now();
      switch (request.kind) {
      case Request::Kind::view:
        completion.kind = CompletionKind::view;
        break;
      case Request::Kind::source_bidi_refinement:
        completion.kind = CompletionKind::source_bidi_refinement;
        break;
      case Request::Kind::source_bidi_visual_index:
        completion.kind = CompletionKind::source_bidi_visual_index;
        break;
      case Request::Kind::find_next:
        completion.kind = CompletionKind::find_next;
        break;
      case Request::Kind::replace_all:
        completion.kind = CompletionKind::edit;
        break;
      case Request::Kind::replace:
        completion.kind = CompletionKind::edit;
        break;
      case Request::Kind::undo:
        completion.kind = CompletionKind::undo;
        break;
      case Request::Kind::redo:
        completion.kind = CompletionKind::redo;
        break;
      case Request::Kind::revert:
        completion.kind = CompletionKind::revert;
        break;
      case Request::Kind::save_as:
        completion.kind = CompletionKind::save_as;
        break;
      case Request::Kind::stream_range:
        completion.kind = CompletionKind::stream_range;
        break;
      }
      completion.request_id = request.request_id;
      completion.document_revision = request.document_revision;
      completion.first_line = request.first_line;
      completion.profile_queued_at = request.profile_queued_at;
      completion.profile_request_started_at =
          request.profile_request_started_at;
      completion.profile_worker_started_at = request.profile_worker_started_at;
      try {
        bool source_snapshot_valid = true;
        if (request.kind == Request::Kind::revert) {
          plainroot::core::stream::FileVersion current_version;
          source_snapshot_valid =
              file_version_known_ &&
              reader_.file_version(current_version, &completion.native_error) ==
                  PLAINROOT_CORE_STREAM_OK &&
              current_version == original_file_version_;
        }

        if (!source_snapshot_valid) {
          completion.edit.result = EditResult::io_error;
          completion.edit.document_revision = document_revision_;
          completion.error = SourceError::source_changed;
        } else if (request.kind == Request::Kind::view ||
                   request.kind == Request::Kind::source_bidi_refinement) {
          if (request.kind == Request::Kind::source_bidi_refinement &&
              latest_request_id_.load(std::memory_order_acquire) !=
                  request.request_id) {
            completion.error = SourceError::cancelled;
          } else {
            completion.error = read_view(request, &completion);
          }
        } else if (request.kind == Request::Kind::source_bidi_visual_index) {
          if (request.document_revision != document_revision_) {
            completion.document_revision = document_revision_;
            completion.error = SourceError::stale_revision;
            bidi_cache_visual_index_task_queued_ = false;
          } else if (bidi_cache_revision_ != request.document_revision ||
                     bidi_cache_line_number_ != request.window_line) {
            completion.error = SourceError::cancelled;
            bidi_cache_visual_index_task_queued_ = false;
          } else {
            bool visual_index_pending = false;
            (void)advance_source_bidi_visual_index(&visual_index_pending);
            completion.source_bidi_visual_index_pending = visual_index_pending;
            if (!visual_index_pending) {
              Request materialize;
              {
                std::lock_guard lock(mutex_);
                if (latest_window_request_valid_ &&
                    latest_window_request_.document_revision ==
                        request.document_revision &&
                    latest_window_request_.window_line == request.window_line &&
                    latest_window_request_.line_count != 0) {
                  materialize.kind = Request::Kind::source_bidi_refinement;
                  materialize.request_id =
                      latest_request_id_.load(std::memory_order_acquire);
                  materialize.document_revision =
                      latest_window_request_.document_revision;
                  materialize.first_line = latest_window_request_.first_line;
                  materialize.line_count = latest_window_request_.line_count;
                  materialize.window_line = latest_window_request_.window_line;
                  materialize.window_offset =
                      latest_window_request_.window_offset;
                }
                if (materialize.request_id != 0) {
                  completion.request_id = materialize.request_id;
                  completion.document_revision = materialize.document_revision;
                  completion.first_line = materialize.first_line;
                }
              }
              completion.error = materialize.request_id != 0
                                     ? read_view(materialize, &completion)
                                     : SourceError::none;
              completion.kind = CompletionKind::source_bidi_visual_index;
            }
          }
        } else if (request.kind == Request::Kind::find_next) {
          if (request.document_revision != document_revision_) {
            completion.document_revision = document_revision_;
            completion.error = SourceError::stale_revision;
          } else {
            completion.error = find_next(request, &completion);
          }
        } else if (request.kind == Request::Kind::replace_all) {
          if (request.document_revision != document_revision_) {
            completion.document_revision = document_revision_;
            completion.edit.result = EditResult::stale_revision;
            completion.error = SourceError::stale_revision;
          } else {
            completion.error =
                process_replace_all_request(request, &completion);
          }
        } else if (request.kind == Request::Kind::save_as) {
          if (request.document_revision != document_revision_) {
            completion.document_revision = document_revision_;
            completion.error = SourceError::stale_revision;
          } else {
            completion.error = save_snapshot(request, &completion);
          }
        } else if (request.kind == Request::Kind::stream_range) {
          if (request.document_revision != document_revision_) {
            completion.document_revision = document_revision_;
            completion.error = SourceError::stale_revision;
          } else {
            completion.error = stream_range(request, &completion);
          }
        } else if (request.kind == Request::Kind::replace) {
          completion.error = process_replace_request(request, &completion);
        } else if (editable_ == nullptr) {
          completion.edit.result = EditResult::not_ready;
          completion.edit.document_revision = document_revision_;
          completion.error = SourceError::io_error;
        } else {
          const SourceProgress previous =
              request.kind == Request::Kind::undo ||
                      request.kind == Request::Kind::redo
                  ? progress()
                  : SourceProgress{};
          if (request.kind == Request::Kind::undo) {
            completion.edit = editable_->undo(request.document_revision);
          } else if (request.kind == Request::Kind::revert) {
            completion.edit = editable_->revert(request.document_revision);
          } else {
            completion.edit = editable_->redo(request.document_revision);
          }
          completion.document_revision = completion.edit.document_revision;
          switch (completion.edit.result) {
          case EditResult::applied:
            document_revision_ = completion.edit.document_revision;
            clear_bidi_analysis_cache();
            if (request.kind == Request::Kind::revert) {
              completion.error = reset_index_after_revert();
            } else if (request.kind == Request::Kind::undo ||
                       request.kind == Request::Kind::redo) {
              completion.error = completion.edit.reset_selection
                                     ? reset_index_after_revert()
                                     : repair_oversized_line_history_edit(
                                           completion.edit, previous);
            } else {
              completion.error = repair_index_after_edit(completion.edit);
            }
            break;
          case EditResult::stale_revision:
            completion.error = SourceError::stale_revision;
            break;
          case EditResult::invalid_text:
            completion.error = SourceError::invalid_text;
            break;
          case EditResult::invalid_range:
            completion.error = SourceError::out_of_range;
            break;
          case EditResult::out_of_memory:
            completion.error = SourceError::out_of_memory;
            break;
          case EditResult::not_ready:
          case EditResult::limit_exceeded:
          case EditResult::no_undo:
          case EditResult::no_redo:
          case EditResult::io_error:
            completion.error = SourceError::io_error;
            break;
          }
          {
            std::lock_guard lock(mutex_);
            progress_.document_revision = document_revision_;
          }
        }
      } catch (...) {
        completion.lines.clear();
        completion.error = SourceError::out_of_memory;
      }
      if (request.kind == Request::Kind::find_next ||
          request.kind == Request::Kind::replace_all) {
        std::lock_guard lock(mutex_);
        if (cancel_active_find_ &&
            !(request.kind == Request::Kind::replace_all &&
              completion.edit.result == EditResult::applied)) {
          completion.error = SourceError::cancelled;
          if (request.kind == Request::Kind::find_next) {
            completion.match_found = false;
            completion.match_start = 0;
            completion.match_end = 0;
            completion.match_line = 0;
          }
        }
        if (active_find_request_id_ == request.request_id)
          active_find_request_id_ = 0;
        cancel_active_find_ = false;
        progress_.search_active = false;
        progress_.search_bytes_scanned = completion.search_bytes_scanned;
      }
      if (request.kind == Request::Kind::stream_range) {
        std::lock_guard lock(mutex_);
        if (active_stream_sink_ == request.stream_sink) {
          active_stream_sink_.reset();
          active_stream_request_id_ = 0;
        }
      }
      if (completion.error == SourceError::source_changed)
        publish_failure(SourceError::source_changed, completion.native_error);

      if (profile_scan &&
          request.kind == Request::Kind::source_bidi_refinement &&
          bidi_cache_analysis_ != nullptr) {
        if (bidi_profile_started_at_.time_since_epoch().count() == 0)
          bidi_profile_started_at_ = request.profile_request_started_at;
        if (request.profile_queued_at.time_since_epoch().count() != 0 &&
            request.profile_worker_started_at >= request.profile_queued_at) {
          const auto queue_wait_ns = static_cast<std::uint64_t>(
              std::chrono::duration_cast<std::chrono::nanoseconds>(
                  request.profile_worker_started_at - request.profile_queued_at)
                  .count());
          bidi_profile_queue_wait_ns_ += queue_wait_ns;
          bidi_profile_max_queue_wait_ns_ =
              std::max(bidi_profile_max_queue_wait_ns_, queue_wait_ns);
        }
        if (bidi_profile_analysis_complete_ && !bidi_profile_reported_ &&
            completion.error == SourceError::none) {
          const auto request_age =
              std::chrono::steady_clock::now() - bidi_profile_started_at_;
          const std::uint64_t request_age_ns = static_cast<std::uint64_t>(
              std::chrono::duration_cast<std::chrono::nanoseconds>(request_age)
                  .count());
          const std::uint64_t accounted_ns =
              bidi_profile_queue_wait_ns_ + bidi_profile_analysis_wall_ns_;
          const std::uint64_t residual_ns =
              request_age_ns > accounted_ns ? request_age_ns - accounted_ns : 0;
          const auto milliseconds = [](std::uint64_t nanoseconds) {
            return static_cast<double>(nanoseconds) / 1'000'000.0;
          };
          std::fprintf(
              stderr,
              "plainroot-editor-large-profile op=source-bidi-analysis "
              "line=%llu slices=%llu source_bytes_scanned=%llu "
              "source_bytes_read=%llu index_capacity_bytes=%llu "
              "analysis_wall_ms=%.3f analysis_cpu_ms=%.3f "
              "queue_wait_ms=%.3f max_slice_wall_ms=%.3f "
              "max_slice_cpu_ms=%.3f max_queue_wait_ms=%.3f "
              "request_age_ms=%.3f unaccounted_ms=%.3f\n",
              static_cast<unsigned long long>(bidi_cache_line_number_),
              static_cast<unsigned long long>(bidi_profile_slices_),
              static_cast<unsigned long long>(
                  bidi_profile_source_bytes_scanned_),
              static_cast<unsigned long long>(bidi_profile_source_bytes_read_),
              static_cast<unsigned long long>(
                  bidi_profile_index_capacity_bytes_),
              milliseconds(bidi_profile_analysis_wall_ns_),
              milliseconds(bidi_profile_analysis_cpu_ns_),
              milliseconds(bidi_profile_queue_wait_ns_),
              milliseconds(bidi_profile_max_slice_wall_ns_),
              milliseconds(bidi_profile_max_slice_cpu_ns_),
              milliseconds(bidi_profile_max_queue_wait_ns_),
              milliseconds(request_age_ns), milliseconds(residual_ns));
          bidi_profile_reported_ = true;
        }
      }

      if (completion.kind == CompletionKind::view &&
          completion.error == SourceError::none &&
          completion.source_bidi_refinement_pending) {
        Request refinement;
        refinement.kind = Request::Kind::source_bidi_refinement;
        refinement.request_id = request.request_id;
        refinement.document_revision = request.document_revision;
        refinement.first_line = request.first_line;
        refinement.line_count = request.line_count;
        refinement.window_line = request.window_line;
        refinement.window_offset = request.window_offset;
        const auto window = std::find_if(
            completion.lines.begin(), completion.lines.end(),
            [&request](const ViewLine &line) {
              return line.windowed && line.line_number == request.window_line;
            });
        if (window == completion.lines.end()) {
          completion.error = SourceError::out_of_range;
          completion.source_bidi_refinement_pending = false;
        } else {
          try {
            refinement.source_bidi_line = *window;
          } catch (...) {
            completion.error = SourceError::out_of_memory;
            completion.source_bidi_refinement_pending = false;
          }
        }
        if (large_document_profile_enabled()) {
          refinement.profile_queued_at = std::chrono::steady_clock::now();
          refinement.profile_request_started_at = refinement.profile_queued_at;
        }
        if (!completion.source_bidi_refinement_pending) {
          state_lock.unlock();
          complete_request(std::move(completion));
          continue;
        }
        try {
          std::lock_guard lock(mutex_);
          if (!stop_requested_ && !worker_done_ &&
              outstanding_requests_ < kMaximumOutstandingRequests &&
              latest_request_id_.load(std::memory_order_acquire) ==
                  request.request_id) {
            requests_.push_back(std::move(refinement));
            ++outstanding_requests_;
            condition_.notify_all();
          } else {
            completion.source_bidi_refinement_pending = false;
          }
        } catch (...) {
          completion.source_bidi_refinement_pending = false;
        }
      }
      bool refinement_requeued = false;
      if (request.kind == Request::Kind::source_bidi_refinement &&
          completion.error == SourceError::none &&
          completion.source_bidi_refinement_pending) {
        try {
          std::lock_guard lock(mutex_);
          if (!stop_requested_ && !worker_done_ &&
              latest_request_id_.load(std::memory_order_acquire) ==
                  request.request_id) {
            if (profile_scan)
              request.profile_queued_at = std::chrono::steady_clock::now();
            requests_.push_back(std::move(request));
            condition_.notify_all();
            refinement_requeued = true;
          }
        } catch (...) {
          completion.error = SourceError::out_of_memory;
          completion.source_bidi_refinement_pending = false;
        }
        if (!refinement_requeued && completion.error == SourceError::none) {
          completion.error = SourceError::cancelled;
          completion.source_bidi_refinement_pending = false;
        }
      }
      if (request.kind == Request::Kind::source_bidi_visual_index &&
          completion.error == SourceError::none &&
          completion.source_bidi_visual_index_pending) {
        bool index_requeued = false;
        try {
          std::lock_guard lock(mutex_);
          if (!stop_requested_ && !worker_done_ &&
              bidi_cache_revision_ == request.document_revision &&
              bidi_cache_line_number_ == request.window_line) {
            if (profile_scan)
              request.profile_queued_at = std::chrono::steady_clock::now();
            requests_.push_back(std::move(request));
            condition_.notify_all();
            index_requeued = true;
          }
        } catch (...) {
          completion.error = SourceError::out_of_memory;
          completion.source_bidi_visual_index_pending = false;
        }
        if (!index_requeued && completion.error == SourceError::none) {
          completion.error = SourceError::cancelled;
          completion.source_bidi_visual_index_pending = false;
        }
        if (index_requeued) {
          state_lock.unlock();
          continue;
        }
      }
      if ((completion.kind == CompletionKind::source_bidi_refinement ||
           completion.kind == CompletionKind::view) &&
          completion.error == SourceError::none &&
          completion.source_bidi_visual_index_pending &&
          !bidi_cache_visual_index_task_queued_) {
        Request index_request;
        index_request.kind = Request::Kind::source_bidi_visual_index;
        index_request.request_id = request.request_id;
        index_request.document_revision = request.document_revision;
        index_request.first_line = request.first_line;
        index_request.line_count = request.line_count;
        index_request.window_line = request.window_line;
        index_request.window_offset = request.window_offset;
        if (profile_scan) {
          index_request.profile_queued_at = std::chrono::steady_clock::now();
          index_request.profile_request_started_at =
              index_request.profile_queued_at;
        }
        try {
          std::lock_guard lock(mutex_);
          if (!stop_requested_ && !worker_done_ &&
              outstanding_requests_ < kMaximumOutstandingRequests &&
              latest_request_id_.load(std::memory_order_acquire) ==
                  request.request_id) {
            requests_.push_back(std::move(index_request));
            ++outstanding_requests_;
            bidi_cache_visual_index_task_queued_ = true;
            condition_.notify_all();
          } else {
            completion.source_bidi_visual_index_pending = false;
          }
        } catch (...) {
          completion.source_bidi_visual_index_pending = false;
        }
      }
      if (large_document_profile_enabled() &&
          completion.error == SourceError::none &&
          ((request.kind == Request::Kind::source_bidi_refinement &&
            completion.kind == CompletionKind::source_bidi_refinement &&
            !completion.source_bidi_refinement_pending) ||
           (request.kind == Request::Kind::source_bidi_visual_index &&
            completion.kind == CompletionKind::source_bidi_visual_index &&
            !completion.source_bidi_visual_index_pending))) {
        completion.source_memory_profile = memory_profile_while_locked();
        completion.source_memory_profile_valid = true;
      }
      state_lock.unlock();
      if (refinement_requeued)
        continue;
      complete_request(std::move(completion));
    } else if (should_scan) {
      const auto lock_wait_started =
          profile_scan ? std::chrono::steady_clock::now()
                       : std::chrono::steady_clock::time_point{};
      std::unique_lock state_lock(document_state_mutex_);
      const auto scan_started = profile_scan
                                    ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
      const auto slice_offset = profile_scan_slices ? scan_offset_ : 0;
      const std::uint64_t scan_cpu_started =
          profile_scan ? large_document_profile_thread_cpu_ns() : 0;
      const bool scan_succeeded = scan_chunk();
      const std::uint64_t scan_cpu_finished =
          profile_scan ? large_document_profile_thread_cpu_ns() : 0;
      const auto scan_finished = profile_scan
                                     ? std::chrono::steady_clock::now()
                                     : std::chrono::steady_clock::time_point{};
      const auto slice_end_offset = profile_scan_slices ? scan_offset_ : 0;
      state_lock.unlock();

      if (profile_scan_slices) {
        const auto ns = [](std::chrono::steady_clock::time_point time) {
          return static_cast<long long>(
              std::chrono::duration_cast<std::chrono::nanoseconds>(
                  time.time_since_epoch()).count());
        };
        std::fprintf(stderr,
                     "plainroot-editor-large-profile op=index-scan-slice "
                     "wait_started_ns=%lld started_ns=%lld finished_ns=%lld "
                     "cpu_ns=%llu start_offset=%llu end_offset=%llu\n",
                     ns(lock_wait_started), ns(scan_started), ns(scan_finished),
                     static_cast<unsigned long long>(
                         scan_cpu_finished >= scan_cpu_started
                             ? scan_cpu_finished - scan_cpu_started : 0),
                     static_cast<unsigned long long>(slice_offset),
                     static_cast<unsigned long long>(slice_end_offset));
      }

      if (profile_scan) {
        scan_profile_lock_wait_ns += static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                scan_started - lock_wait_started)
                .count());
        scan_profile_wall_ns += static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(scan_finished -
                                                                 scan_started)
                .count());
        if (scan_cpu_started != 0 && scan_cpu_finished >= scan_cpu_started)
          scan_profile_cpu_ns += scan_cpu_finished - scan_cpu_started;
        ++scan_profile_chunks;

        const SourceProgress current = progress();
        const bool report_scan =
            current.index_complete || current.failed ||
            (current.bytes_scanned >= scan_profile_reported_bytes &&
             current.bytes_scanned - scan_profile_reported_bytes >=
                 kScanProfileReportBytes);
        if (report_scan) {
          const auto milliseconds = [](std::uint64_t nanoseconds) {
            return static_cast<double>(nanoseconds) / 1'000'000.0;
          };
          std::fprintf(
              stderr,
              "plainroot-editor-large-profile op=index-scan-batch "
              "bytes=%llu chunks=%llu wall_ms=%.3f cpu_ms=%.3f "
              "document_lock_wait_ms=%.3f complete=%u failed=%u\n",
              static_cast<unsigned long long>(
                  current.bytes_scanned >= scan_profile_reported_bytes
                      ? current.bytes_scanned - scan_profile_reported_bytes
                      : current.bytes_scanned),
              static_cast<unsigned long long>(scan_profile_chunks),
              milliseconds(scan_profile_wall_ns),
              milliseconds(scan_profile_cpu_ns),
              milliseconds(scan_profile_lock_wait_ns),
              current.index_complete ? 1U : 0U, current.failed ? 1U : 0U);
          scan_profile_reported_bytes = current.bytes_scanned;
          scan_profile_lock_wait_ns = 0;
          scan_profile_wall_ns = 0;
          scan_profile_cpu_ns = 0;
          scan_profile_chunks = 0;
        }
      }
      if (!scan_succeeded)
        return;
      std::this_thread::yield();
    }
  }

  std::lock_guard lock(mutex_);
  worker_done_ = true;
  condition_.notify_all();
}

void LargeDocumentSource::publish_failure(SourceError error,
                                          std::int32_t native_error) {
  scan_failed_ = true;
  {
    std::lock_guard lock(mutex_);
    progress_.failed = true;
    progress_.error = error;
    progress_.native_error = native_error;
    progress_.bytes_scanned = scan_offset_;
    progress_.known_line_starts = next_line_number_;
    progress_.indexed_line_starts = next_line_number_;
    progress_.index_complete = false;
    progress_.oversized_line_count = oversized_lines_.size();
    progress_.sparse_index_bytes = index_storage_bytes();
    worker_done_ = true;
    while (!requests_.empty()) {
      Request request = std::move(requests_.front());
      requests_.pop_front();
      ViewCompletion completion;
      completion.request_id = request.request_id;
      completion.document_revision = request.document_revision;
      completion.first_line = request.first_line;
      completion.error = error;
      completion.native_error = native_error;
      try {
        completions_.push_back(std::move(completion));
      } catch (...) {
        if (outstanding_requests_ > 0)
          --outstanding_requests_;
      }
    }
  }
  condition_.notify_all();
  notify_wakeup();
}

void LargeDocumentSource::complete_request(ViewCompletion completion) {
  const bool profile_partial_view_pause =
      large_document_profile_pending_view_edit() &&
      completion.kind == CompletionKind::view &&
      completion.error == SourceError::none && !completion.range_complete &&
      !completion.index_complete;
  if (large_document_profile_enabled())
    completion.profile_worker_completed_at = std::chrono::steady_clock::now();
  {
    std::lock_guard lock(mutex_);
    if (stop_requested_)
      return;
    try {
      completions_.push_back(std::move(completion));
    } catch (...) {
      progress_.failed = true;
      progress_.error = SourceError::out_of_memory;
      worker_done_ = true;
      if (outstanding_requests_ > 0)
        --outstanding_requests_;
      while (!requests_.empty()) {
        requests_.pop_front();
        if (outstanding_requests_ > 0)
          --outstanding_requests_;
      }
    }
  }
  condition_.notify_all();
  notify_wakeup();
  if (profile_partial_view_pause)
    std::this_thread::sleep_for(std::chrono::milliseconds(75));
}

void LargeDocumentSource::notify_wakeup() {
  if (wakeup_ != nullptr)
    wakeup_(wakeup_data_);
}

const char *source_error_name(SourceError error) {
  switch (error) {
  case SourceError::none:
    return "none";
  case SourceError::open_failed:
    return "open-failed";
  case SourceError::io_error:
    return "io-error";
  case SourceError::invalid_text:
    return "invalid-text";
  case SourceError::result_too_large:
    return "result-too-large";
  case SourceError::out_of_memory:
    return "out-of-memory";
  case SourceError::out_of_range:
    return "out-of-range";
  case SourceError::source_changed:
    return "source-changed";
  case SourceError::index_budget_exceeded:
    return "index-budget-exceeded";
  case SourceError::stale_revision:
    return "stale-revision";
  case SourceError::cancelled:
    return "cancelled";
  }
  return "unknown";
}

} // namespace plainroot::editor::prototype
