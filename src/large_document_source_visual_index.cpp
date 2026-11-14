#include "large_document_profile.hpp"
#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <cstdio>

namespace plainroot::editor::prototype {
namespace {

constexpr std::size_t kMaximumCachedBidiIndexBytes = 16 * 1024 * 1024;
constexpr std::size_t kMaximumBidiWindowRuns = 4096;
constexpr std::uint32_t kSourceBidiBytesPerWorkerSlice = 256 * 1024;

}  // namespace

bool LargeDocumentSource::advance_source_bidi_visual_index(bool *pending) {
  if (pending != nullptr) *pending = false;
  if (bidi_cache_visual_index_ == nullptr || bidi_cache_analysis_ == nullptr ||
      bidi_cache_revision_ != document_revision_)
    return false;

  const std::uint64_t active_request_id =
      latest_request_id_.load(std::memory_order_acquire);
  bidi_active_request_id_.store(active_request_id, std::memory_order_release);
  struct ActiveRequestReset final {
    std::atomic<std::uint64_t> &request_id;
    ~ActiveRequestReset() {
      request_id.store(0, std::memory_order_release);
    }
  } active_request_reset{bidi_active_request_id_};

  const std::uint32_t advance_status =
      plainroot_render_text_bidi_source_visual_index_advance_v1(
          bidi_cache_visual_index_, kSourceBidiBytesPerWorkerSlice);
  plainroot_render_text_bidi_source_visual_index_metrics_v1 metrics{};
  metrics.struct_size = sizeof(metrics);
  if (!plainroot_render_text_bidi_source_visual_index_get_metrics_v1(
          bidi_cache_visual_index_, &metrics)) {
    bidi_cache_visual_index_task_queued_ = false;
    return false;
  }
  bidi_cache_visual_index_capacity_bytes_ =
      static_cast<std::size_t>(metrics.retained_capacity_bytes);

  if (advance_status ==
          PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_CANCELLED ||
      metrics.status ==
          PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_IN_PROGRESS) {
    if (pending != nullptr) *pending = true;
    return false;
  }

  bidi_cache_visual_index_task_queued_ = false;
  if (metrics.status == PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_OK) {
    if (!bidi_cache_visual_index_reported_ &&
        large_document_profile_enabled()) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile "
                   "op=source-bidi-visual-index line=%llu status=%u "
                   "bytes_scanned=%llu bytes_read=%llu runs=%zu "
                   "capacity_bytes=%llu limit_bytes=%llu\n",
                   static_cast<unsigned long long>(bidi_cache_line_number_),
                   metrics.status,
                   static_cast<unsigned long long>(metrics.source_bytes_scanned),
                   static_cast<unsigned long long>(metrics.source_bytes_read),
                   metrics.visual_run_count,
                   static_cast<unsigned long long>(
                       metrics.retained_capacity_bytes),
                   static_cast<unsigned long long>(
                       metrics.maximum_retained_bytes));
      bidi_cache_visual_index_reported_ = true;
    }
    return true;
  }

  if (large_document_profile_enabled())
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=source-bidi-visual-index line=%llu status=%u "
                 "bytes_scanned=%llu bytes_read=%llu capacity_bytes=%llu "
                 "limit_bytes=%llu\n",
                 static_cast<unsigned long long>(bidi_cache_line_number_),
                 metrics.status,
                 static_cast<unsigned long long>(metrics.source_bytes_scanned),
                 static_cast<unsigned long long>(metrics.source_bytes_read),
                 static_cast<unsigned long long>(
                     metrics.retained_capacity_bytes),
                 static_cast<unsigned long long>(
                     metrics.maximum_retained_bytes));
  return false;
}

bool LargeDocumentSource::attach_source_bidi_navigation(ViewLine *line) {
  if (line == nullptr || bidi_cache_visual_index_ == nullptr ||
      line->source_bidi_visual_runs.empty() ||
      line->source_bidi_visual_runs.size() > kMaximumBidiWindowRuns)
    return false;

  plainroot_render_text_bidi_source_visual_index_metrics_v1 metrics{};
  metrics.struct_size = sizeof(metrics);
  if (!plainroot_render_text_bidi_source_visual_index_get_metrics_v1(
          bidi_cache_visual_index_, &metrics) ||
      metrics.status != PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_OK ||
      metrics.source_identity != 1 ||
      metrics.source_revision != document_revision_ ||
      metrics.source_byte_length != line->byte_length ||
      metrics.visual_run_count == 0)
    return false;

  try {
    line->source_bidi_navigation_runs.clear();
    line->source_bidi_navigation_runs.reserve(
        line->source_bidi_visual_runs.size());
    for (const auto &window_run : line->source_bidi_visual_runs) {
      SourceBidiNavigationRun navigation;
      navigation.window_byte_start = window_run.byte_start;
      navigation.window_byte_end = window_run.byte_end;
      navigation.current.struct_size = sizeof(navigation.current);
      if (!plainroot_render_text_bidi_source_visual_index_get_run_at_caret_v1(
              bidi_cache_visual_index_, 1, document_revision_,
              window_run.byte_start,
              PLAINROOT_RENDER_TEXT_CARET_AFFINITY_LEADING,
              &navigation.current) ||
          navigation.current.byte_start > window_run.byte_start ||
          navigation.current.byte_end < window_run.byte_end) {
        line->source_bidi_navigation_runs.clear();
        return false;
      }
      if (navigation.current.visual_order != 0) {
        navigation.previous.struct_size = sizeof(navigation.previous);
        navigation.has_previous =
            plainroot_render_text_bidi_source_visual_index_get_visual_run_v1(
                bidi_cache_visual_index_, 1, document_revision_,
                static_cast<std::size_t>(
                    navigation.current.visual_order - 1),
                &navigation.previous) != 0;
        if (!navigation.has_previous) {
          line->source_bidi_navigation_runs.clear();
          return false;
        }
      }
      if (navigation.current.visual_order + 1 < metrics.visual_run_count) {
        navigation.next.struct_size = sizeof(navigation.next);
        navigation.has_next =
            plainroot_render_text_bidi_source_visual_index_get_visual_run_v1(
                bidi_cache_visual_index_, 1, document_revision_,
                static_cast<std::size_t>(
                    navigation.current.visual_order + 1),
                &navigation.next) != 0;
        if (!navigation.has_next) {
          line->source_bidi_navigation_runs.clear();
          return false;
        }
      }
      line->source_bidi_navigation_runs.push_back(navigation);
    }
  } catch (...) {
    line->source_bidi_navigation_runs.clear();
    return false;
  }

  line->source_bidi_global_navigation_resolved = true;
  return true;
}

}  // namespace plainroot::editor::prototype
