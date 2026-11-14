#include "large_document_profile.hpp"
#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <cstdio>

namespace plainroot::editor::prototype {
namespace {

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

  const bool profile_index = large_document_profile_enabled();
  const auto slice_wall_started =
      profile_index ? std::chrono::steady_clock::now()
                    : std::chrono::steady_clock::time_point{};
  const std::uint64_t slice_cpu_started =
      profile_index ? large_document_profile_thread_cpu_ns() : 0;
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
  if (profile_index) {
    const auto slice_wall_finished = std::chrono::steady_clock::now();
    const std::uint64_t slice_cpu_finished =
        large_document_profile_thread_cpu_ns();
    const std::uint64_t slice_wall_ns = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            slice_wall_finished - slice_wall_started)
            .count());
    const std::uint64_t slice_cpu_ns =
        slice_cpu_finished >= slice_cpu_started
            ? slice_cpu_finished - slice_cpu_started
            : 0;
    ++bidi_visual_profile_slices_;
    bidi_visual_profile_wall_ns_ += slice_wall_ns;
    bidi_visual_profile_cpu_ns_ += slice_cpu_ns;
    bidi_visual_profile_max_slice_wall_ns_ =
        std::max(bidi_visual_profile_max_slice_wall_ns_, slice_wall_ns);
    bidi_visual_profile_max_slice_cpu_ns_ =
        std::max(bidi_visual_profile_max_slice_cpu_ns_, slice_cpu_ns);
  }

  const auto log_profile = [&](std::uint32_t status) {
    if (!profile_index || bidi_cache_visual_index_reported_)
      return;
    if (bidi_visual_profile_started_at_.time_since_epoch().count() == 0)
      bidi_visual_profile_started_at_ = slice_wall_started;
    const auto now = std::chrono::steady_clock::now();
    const std::uint64_t request_age_ns = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            now - bidi_visual_profile_started_at_)
            .count());
    const std::uint64_t accounted_ns =
        bidi_visual_profile_queue_wait_ns_ + bidi_visual_profile_wall_ns_;
    const std::uint64_t unaccounted_ns =
        request_age_ns > accounted_ns ? request_age_ns - accounted_ns : 0;
    const auto milliseconds = [](std::uint64_t nanoseconds) {
      return static_cast<double>(nanoseconds) / 1'000'000.0;
    };
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=source-bidi-visual-index line=%llu status=%u "
                 "slices=%llu runs=%zu bytes_scanned=%llu bytes_read=%llu "
                 "capacity_bytes=%llu limit_bytes=%llu "
                 "index_wall_ms=%.3f index_cpu_ms=%.3f "
                 "queue_wait_ms=%.3f max_slice_wall_ms=%.3f "
                 "max_slice_cpu_ms=%.3f max_queue_wait_ms=%.3f "
                 "request_age_ms=%.3f unaccounted_ms=%.3f\n",
                 static_cast<unsigned long long>(bidi_cache_line_number_),
                 status,
                 static_cast<unsigned long long>(bidi_visual_profile_slices_),
                 metrics.visual_run_count,
                 static_cast<unsigned long long>(metrics.source_bytes_scanned),
                 static_cast<unsigned long long>(metrics.source_bytes_read),
                 static_cast<unsigned long long>(metrics.retained_capacity_bytes),
                 static_cast<unsigned long long>(metrics.maximum_retained_bytes),
                 milliseconds(bidi_visual_profile_wall_ns_),
                 milliseconds(bidi_visual_profile_cpu_ns_),
                 milliseconds(bidi_visual_profile_queue_wait_ns_),
                 milliseconds(bidi_visual_profile_max_slice_wall_ns_),
                 milliseconds(bidi_visual_profile_max_slice_cpu_ns_),
                 milliseconds(bidi_visual_profile_max_queue_wait_ns_),
                 milliseconds(request_age_ns), milliseconds(unaccounted_ns));
    bidi_cache_visual_index_reported_ = true;
  };

  if (advance_status ==
          PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_CANCELLED ||
      metrics.status ==
          PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_IN_PROGRESS) {
    if (pending != nullptr) *pending = true;
    return false;
  }

  bidi_cache_visual_index_task_queued_ = false;
  if (metrics.status == PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_OK) {
    log_profile(metrics.status);
    return true;
  }

  log_profile(metrics.status);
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
  line->source_bidi_global_navigation_status =
      PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_OK;
  return true;
}

}  // namespace plainroot::editor::prototype
