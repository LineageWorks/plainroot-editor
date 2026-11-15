#include "large_document_profile.hpp"
#include "large_document_source_prototype.hpp"

#include "large_document_piece_table_prototype.hpp"

#include <plainroot/render/text_bidi_source_prototype.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <limits>
#include <span>

namespace plainroot::editor::prototype {
namespace {

constexpr std::uint64_t kMaximumBidiParagraphBytes = 256 * 1024 * 1024;
constexpr std::size_t kMaximumCachedBidiAnalysisBytes = 16 * 1024 * 1024;
constexpr std::size_t kMaximumCachedBidiWindowBytes = 16 * 1024 * 1024;
constexpr std::size_t kMaximumBidiWindowRuns = 4096;
constexpr std::uint32_t kSourceBidiBytesPerWorkerSlice = 256 * 1024;

}  // namespace

void LargeDocumentSource::clear_bidi_analysis_cache() noexcept {
  if (bidi_cache_visual_index_ != nullptr)
    plainroot_render_text_bidi_source_visual_index_destroy_v1(
        bidi_cache_visual_index_);
  bidi_cache_visual_index_ = nullptr;
  bidi_cache_visual_index_capacity_bytes_ = 0;
  bidi_cache_visual_index_task_queued_ = false;
  bidi_cache_visual_index_reported_ = false;
  bidi_visual_profile_slices_ = 0;
  bidi_visual_profile_wall_ns_ = 0;
  bidi_visual_profile_cpu_ns_ = 0;
  bidi_visual_profile_queue_wait_ns_ = 0;
  bidi_visual_profile_max_slice_wall_ns_ = 0;
  bidi_visual_profile_max_slice_cpu_ns_ = 0;
  bidi_visual_profile_max_queue_wait_ns_ = 0;
  bidi_visual_profile_started_at_ = {};
  if (bidi_cache_analysis_ != nullptr)
    plainroot_render_text_bidi_source_analysis_destroy_v1(
        bidi_cache_analysis_);
  bidi_cache_analysis_ = nullptr;
  bidi_cache_revision_ = 0;
  bidi_cache_line_number_ = 0;
  bidi_cache_line_offset_ = 0;
  bidi_cache_line_length_ = 0;
  bidi_cache_paragraph_direction_ = 0;
  bidi_cache_capacity_bytes_ = 0;
  bidi_cache_index_reported_ = false;
  bidi_profile_slices_ = 0;
  bidi_profile_analysis_wall_ns_ = 0;
  bidi_profile_analysis_cpu_ns_ = 0;
  bidi_profile_queue_wait_ns_ = 0;
  bidi_profile_max_slice_wall_ns_ = 0;
  bidi_profile_max_slice_cpu_ns_ = 0;
  bidi_profile_max_queue_wait_ns_ = 0;
  bidi_profile_source_bytes_scanned_ = 0;
  bidi_profile_source_bytes_read_ = 0;
  bidi_profile_index_capacity_bytes_ = 0;
  bidi_profile_started_at_ = {};
  bidi_profile_analysis_complete_ = false;
  bidi_profile_reported_ = false;
}

std::uint32_t LargeDocumentSource::bidi_source_read_at(
    void *user_data, std::uint64_t identity, std::uint64_t revision,
    std::uint64_t byte_offset, char *destination,
    std::size_t requested_bytes, std::size_t *bytes_read) noexcept {
  if (bytes_read != nullptr) *bytes_read = 0;
  auto *source = static_cast<LargeDocumentSource *>(user_data);
  if (source != nullptr) {
    const std::uint64_t active_request_id =
        source->bidi_active_request_id_.load(std::memory_order_acquire);
    if (active_request_id != 0 &&
        source->latest_request_id_.load(std::memory_order_acquire) !=
            active_request_id)
      return PLAINROOT_RENDER_TEXT_BIDI_SOURCE_READ_CANCELLED;
  }
  if (source == nullptr || bytes_read == nullptr ||
      (requested_bytes != 0 && destination == nullptr) ||
      source->editable_ == nullptr || identity != 1 ||
      revision != source->bidi_cache_revision_ ||
      revision != source->document_revision_ ||
      byte_offset > source->bidi_cache_line_length_ ||
      requested_bytes > source->bidi_cache_line_length_ - byte_offset ||
      byte_offset > std::numeric_limits<std::uint64_t>::max() -
                        source->bidi_cache_line_offset_)
    return PLAINROOT_RENDER_TEXT_BIDI_SOURCE_READ_ERROR;
  if (requested_bytes == 0)
    return PLAINROOT_RENDER_TEXT_BIDI_SOURCE_READ_OK;

  try {
    std::int32_t native_error = 0;
    const SourceError result = source->editable_->read(
        source->bidi_cache_line_offset_ + byte_offset,
        std::span<char>(destination, requested_bytes), bytes_read,
        &native_error);
    if (result == SourceError::none)
      return PLAINROOT_RENDER_TEXT_BIDI_SOURCE_READ_OK;
    if (result == SourceError::stale_revision ||
        result == SourceError::source_changed)
      return PLAINROOT_RENDER_TEXT_BIDI_SOURCE_READ_CHANGED;
    if (result == SourceError::cancelled)
      return PLAINROOT_RENDER_TEXT_BIDI_SOURCE_READ_CANCELLED;
  } catch (...) {
  }
  *bytes_read = 0;
  return PLAINROOT_RENDER_TEXT_BIDI_SOURCE_READ_ERROR;
}

bool LargeDocumentSource::resolve_source_bidi_window(ViewLine *line,
                                                     std::uint64_t request_id,
                                                     bool *cancelled,
                                                     bool *pending,
                                                     bool *visual_index_pending) {
  if (cancelled != nullptr) *cancelled = false;
  if (pending != nullptr) *pending = false;
  if (visual_index_pending != nullptr) *visual_index_pending = false;
  bidi_active_request_id_.store(request_id, std::memory_order_release);
  struct ActiveRequestReset final {
    std::atomic<std::uint64_t> &request_id;
    ~ActiveRequestReset() {
      request_id.store(0, std::memory_order_release);
    }
  } active_request_reset{bidi_active_request_id_};

  if (request_id == 0 ||
      latest_request_id_.load(std::memory_order_acquire) != request_id) {
    if (cancelled != nullptr) *cancelled = true;
    return false;
  }
  if (line == nullptr || !line->windowed || line->utf8.empty() ||
      line->shaping_context_is_complete_paragraph ||
      line->byte_length == 0 ||
      line->byte_length > kMaximumBidiParagraphBytes ||
      line->window_offset > line->byte_length ||
      line->utf8.size() > line->byte_length - line->window_offset ||
      line->paragraph_summary.kind != ParagraphSummaryKind::unsupported ||
      editable_ == nullptr)
    return false;

  const bool cache_matches =
      bidi_cache_analysis_ != nullptr &&
      bidi_cache_revision_ == document_revision_ &&
      bidi_cache_line_number_ == line->line_number &&
      bidi_cache_line_offset_ == line->document_byte_offset &&
      bidi_cache_line_length_ == line->byte_length;
  if (!cache_matches) {
    clear_bidi_analysis_cache();
    bidi_cache_revision_ = document_revision_;
    bidi_cache_line_number_ = line->line_number;
    bidi_cache_line_offset_ = line->document_byte_offset;
    bidi_cache_line_length_ = line->byte_length;

    plainroot_render_text_bidi_source_options_v1 options{};
    options.struct_size = sizeof(options);
    options.source.struct_size = sizeof(options.source);
    options.source.user_data = this;
    options.source.read_at = &LargeDocumentSource::bidi_source_read_at;
    options.source.byte_length = line->byte_length;
    options.source.identity = 1;
    options.source.revision = document_revision_;
    const std::uint32_t indexed_base_direction =
        line->paragraph_summary.base_direction;
    if (indexed_base_direction == kParagraphDirectionLtr) {
      options.paragraph_direction =
          PLAINROOT_RENDER_TEXT_PARAGRAPH_DIRECTION_LTR;
    } else if (indexed_base_direction == kParagraphDirectionRtl) {
      options.paragraph_direction =
          PLAINROOT_RENDER_TEXT_PARAGRAPH_DIRECTION_RTL;
    } else {
      options.paragraph_direction =
          PLAINROOT_RENDER_TEXT_PARAGRAPH_DIRECTION_AUTO;
    }
    bidi_cache_paragraph_direction_ = options.paragraph_direction;
    bidi_cache_analysis_ =
        plainroot_render_text_bidi_source_analysis_create_incremental_v1(
            &options);

    if (bidi_cache_analysis_ == nullptr) {
      clear_bidi_analysis_cache();
      return false;
    }
  }

  const bool profile_bidi = large_document_profile_enabled();
  const auto source_window_profile_started =
      profile_bidi ? std::chrono::steady_clock::now()
                   : std::chrono::steady_clock::time_point{};
  double window_resolve_ms = 0.0;
  double window_edges_ms = 0.0;
  double window_run_copy_ms = 0.0;
  double visual_navigation_ms = 0.0;
  const auto analysis_wall_started =
      profile_bidi ? std::chrono::steady_clock::now()
                   : std::chrono::steady_clock::time_point{};
  const std::uint64_t analysis_cpu_started =
      profile_bidi ? large_document_profile_thread_cpu_ns() : 0;
  const std::uint32_t advance_status =
      plainroot_render_text_bidi_source_analysis_advance_v1(
          bidi_cache_analysis_, kSourceBidiBytesPerWorkerSlice);
  plainroot_render_text_bidi_source_metrics_v1 metrics{};
  metrics.struct_size = sizeof(metrics);
  if (!plainroot_render_text_bidi_source_analysis_get_metrics_v1(
          bidi_cache_analysis_, &metrics)) {
    clear_bidi_analysis_cache();
    return false;
  }
  if (profile_bidi) {
    const std::uint64_t analysis_cpu_finished =
        large_document_profile_thread_cpu_ns();
    const auto analysis_wall_finished = std::chrono::steady_clock::now();
    const std::uint64_t slice_cpu_ns =
        analysis_cpu_finished >= analysis_cpu_started
            ? analysis_cpu_finished - analysis_cpu_started
            : 0;
    const std::uint64_t slice_wall_ns = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            analysis_wall_finished - analysis_wall_started)
            .count());
    ++bidi_profile_slices_;
    bidi_profile_analysis_wall_ns_ += slice_wall_ns;
    bidi_profile_analysis_cpu_ns_ += slice_cpu_ns;
    bidi_profile_max_slice_wall_ns_ =
        std::max(bidi_profile_max_slice_wall_ns_, slice_wall_ns);
    bidi_profile_max_slice_cpu_ns_ =
        std::max(bidi_profile_max_slice_cpu_ns_, slice_cpu_ns);
    bidi_profile_source_bytes_scanned_ = metrics.source_bytes_scanned;
    bidi_profile_source_bytes_read_ = metrics.source_bytes_read;
    bidi_profile_index_capacity_bytes_ =
        metrics.retained_index_capacity_bytes;
  }
  bidi_cache_capacity_bytes_ =
      static_cast<std::size_t>(metrics.retained_index_capacity_bytes);
  if (advance_status == PLAINROOT_RENDER_TEXT_BIDI_SOURCE_CANCELLED) {
    if (cancelled != nullptr) *cancelled = true;
    return false;
  }
  if (metrics.status == PLAINROOT_RENDER_TEXT_BIDI_SOURCE_IN_PROGRESS) {
    if (pending != nullptr) *pending = true;
    return false;
  }
  if (metrics.status != PLAINROOT_RENDER_TEXT_BIDI_SOURCE_OK ||
      metrics.n0_status != PLAINROOT_RENDER_TEXT_BIDI_SOURCE_N0_COMPLETE ||
      metrics.retained_index_capacity_bytes >
          kMaximumCachedBidiAnalysisBytes) {
    clear_bidi_analysis_cache();
    return false;
  }
  bidi_profile_analysis_complete_ = true;
  if (!bidi_cache_index_reported_ && large_document_profile_enabled()) {
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=source-bidi-index "
                 "line=%llu direction=%u bytes_scanned=%llu "
                 "bytes_read=%llu index_capacity_bytes=%llu\n",
                 static_cast<unsigned long long>(line->line_number),
                 bidi_cache_paragraph_direction_,
                 static_cast<unsigned long long>(metrics.source_bytes_scanned),
                 static_cast<unsigned long long>(metrics.source_bytes_read),
                 static_cast<unsigned long long>(
                     metrics.retained_index_capacity_bytes));
    bidi_cache_index_reported_ = true;
  }

  const auto window_resolve_started =
      profile_bidi ? std::chrono::steady_clock::now()
                   : std::chrono::steady_clock::time_point{};
  std::unique_ptr<plainroot_render_text_bidi_source_window_v1,
                  decltype(&plainroot_render_text_bidi_source_window_destroy_v1)>
      window(plainroot_render_text_bidi_source_analysis_resolve_window_v1(
                 bidi_cache_analysis_, 1, document_revision_,
                 line->window_offset, line->utf8.size()),
             plainroot_render_text_bidi_source_window_destroy_v1);
  if (profile_bidi)
    window_resolve_ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() -
                            window_resolve_started)
                            .count();
  if (window == nullptr) return false;

  plainroot_render_text_bidi_source_window_metrics_v1 window_metrics{};
  window_metrics.struct_size = sizeof(window_metrics);
  if (!plainroot_render_text_bidi_source_window_get_metrics_v1(
          window.get(), &window_metrics))
    return false;
  if (window_metrics.status == PLAINROOT_RENDER_TEXT_BIDI_SOURCE_CANCELLED) {
    if (cancelled != nullptr) *cancelled = true;
    return false;
  }
  if (window_metrics.status != PLAINROOT_RENDER_TEXT_BIDI_SOURCE_OK ||
      window_metrics.paragraph_level > 1 ||
      window_metrics.retained_window_capacity_bytes >
          kMaximumCachedBidiWindowBytes ||
      window_metrics.item_count > line->utf8.size())
    return false;

  plainroot_render_text_bidi_source_window_edges_v1 edges{};
  edges.struct_size = sizeof(edges);
  const auto window_edges_started =
      profile_bidi ? std::chrono::steady_clock::now()
                   : std::chrono::steady_clock::time_point{};
  if (!plainroot_render_text_bidi_source_analysis_resolve_window_edges_v1(
          bidi_cache_analysis_, 1, document_revision_, line->window_offset,
          line->utf8.size(), &edges))
    return false;
  if (profile_bidi)
    window_edges_ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() -
                          window_edges_started)
                          .count();
  if (edges.status == PLAINROOT_RENDER_TEXT_BIDI_SOURCE_CANCELLED) {
    if (cancelled != nullptr) *cancelled = true;
    return false;
  }
  if (edges.status == PLAINROOT_RENDER_TEXT_BIDI_SOURCE_CHANGED ||
      edges.status == PLAINROOT_RENDER_TEXT_BIDI_SOURCE_STALE)
    return false;

  const std::size_t run_count =
      plainroot_render_text_bidi_source_window_visual_run_count_v1(
          window.get());
  if (run_count == 0 || run_count > kMaximumBidiWindowRuns) return false;
  const auto window_run_copy_started =
      profile_bidi ? std::chrono::steady_clock::now()
                   : std::chrono::steady_clock::time_point{};
  try {
    line->source_bidi_visual_runs.clear();
    line->source_bidi_visual_runs.reserve(run_count);
    for (std::size_t index = 0; index < run_count; ++index) {
      plainroot_render_text_bidi_source_visual_run_v1 run{};
      run.struct_size = sizeof(run);
      if (!plainroot_render_text_bidi_source_window_get_visual_run_v1(
              window.get(), index, &run)) {
        line->source_bidi_visual_runs.clear();
        return false;
      }
      line->source_bidi_visual_runs.push_back(run);
    }
  } catch (...) {
    line->source_bidi_visual_runs.clear();
    return false;
  }
  if (profile_bidi)
    window_run_copy_ms = std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() -
                             window_run_copy_started)
                             .count();

  line->source_bidi_paragraph_level = window_metrics.paragraph_level;
  line->source_bidi_has_preceding_level =
      edges.status == PLAINROOT_RENDER_TEXT_BIDI_SOURCE_OK &&
      edges.has_preceding_level != 0;
  line->source_bidi_preceding_resolved_level =
      line->source_bidi_has_preceding_level
          ? edges.preceding_resolved_level
          : 0;
  line->source_bidi_has_following_level =
      edges.status == PLAINROOT_RENDER_TEXT_BIDI_SOURCE_OK &&
      edges.has_following_level != 0;
  line->source_bidi_following_resolved_level =
      line->source_bidi_has_following_level
          ? edges.following_resolved_level
          : 0;
  line->source_bidi_window_resolved = true;

  if (bidi_cache_visual_index_ == nullptr) {
    bidi_cache_visual_index_ =
        plainroot_render_text_bidi_source_visual_index_create_v1(
            bidi_cache_analysis_, bidi_visual_index_limit_bytes_);
  }
  if (bidi_cache_visual_index_ == nullptr) {
    line->source_bidi_global_navigation_status =
        PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_RESOURCE_LIMIT;
    return true;
  }

  plainroot_render_text_bidi_source_visual_index_metrics_v1 index_metrics{};
  index_metrics.struct_size = sizeof(index_metrics);
  if (!plainroot_render_text_bidi_source_visual_index_get_metrics_v1(
          bidi_cache_visual_index_, &index_metrics)) {
    line->source_bidi_global_navigation_status =
        PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_READ_FAILED;
    return true;
  }
  bidi_cache_visual_index_capacity_bytes_ =
      static_cast<std::size_t>(index_metrics.retained_capacity_bytes);
  line->source_bidi_global_navigation_status = index_metrics.status;
  if (index_metrics.status ==
      PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_IN_PROGRESS) {
    if (visual_index_pending != nullptr) *visual_index_pending = true;
  } else if (index_metrics.status ==
                 PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_OK) {
    const auto visual_navigation_started =
        profile_bidi ? std::chrono::steady_clock::now()
                     : std::chrono::steady_clock::time_point{};
    if (!attach_source_bidi_navigation(line)) {
      line->source_bidi_global_navigation_resolved = false;
      line->source_bidi_global_navigation_status =
          PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_RESOURCE_LIMIT;
      line->source_bidi_navigation_runs.clear();
    }
    if (profile_bidi)
      visual_navigation_ms = std::chrono::duration<double, std::milli>(
                                 std::chrono::steady_clock::now() -
                                 visual_navigation_started)
                                 .count();
  }
  if (profile_bidi) {
    const double source_window_total_ms =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - source_window_profile_started)
            .count();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=source-bidi-window "
                 "line=%llu bytes=%zu local_runs=%zu "
                 "window_resolve_ms=%.3f edges_ms=%.3f run_copy_ms=%.3f "
                 "visual_navigation_ms=%.3f total_ms=%.3f\n",
                 static_cast<unsigned long long>(line->line_number),
                 line->utf8.size(), run_count, window_resolve_ms,
                 window_edges_ms, window_run_copy_ms, visual_navigation_ms,
                 source_window_total_ms);
  }
  return true;
}

}  // namespace plainroot::editor::prototype
