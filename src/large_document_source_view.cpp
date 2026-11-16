#include "large_document_source_internal.hpp"
#include "large_document_profile.hpp"
#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <span>
#include <utility>

namespace plainroot::editor::prototype {
namespace {

constexpr std::uint64_t kMaximumBidiParagraphBytes = 256ULL * 1024 * 1024;

bool needs_source_bidi_refinement(const ViewLine &line) {
  return line.windowed && !line.shaping_context_is_complete_paragraph &&
         line.byte_length != 0 &&
         line.byte_length <= kMaximumBidiParagraphBytes &&
         line.paragraph_summary.kind == ParagraphSummaryKind::unsupported;
}

}  // namespace

using detail::accept_utf8_byte;
using detail::kScanChunkBytes;
using detail::kSparseLineStride;
using detail::scanned_current_line_bytes;

SourceError LargeDocumentSource::read_view(Request &request,
                                           ViewCompletion *completion) {
  if (completion == nullptr)
    return SourceError::io_error;

  const auto cached_source_bidi_index_settled = [this](const ViewLine &line) {
    if (bidi_cache_analysis_ == nullptr ||
        !bidi_profile_analysis_complete_ ||
        bidi_cache_revision_ != document_revision_ ||
        bidi_cache_line_number_ != line.line_number ||
        bidi_cache_line_offset_ != line.document_byte_offset ||
        bidi_cache_line_length_ != line.byte_length ||
        bidi_cache_visual_index_ == nullptr)
      return false;
    plainroot_render_text_bidi_source_visual_index_metrics_v1 metrics{};
    metrics.struct_size = sizeof(metrics);
    return plainroot_render_text_bidi_source_visual_index_get_metrics_v1(
               bidi_cache_visual_index_, &metrics) != 0 &&
           metrics.status !=
               PLAINROOT_RENDER_TEXT_BIDI_SOURCE_VISUAL_INDEX_IN_PROGRESS;
  };

  const SourceProgress current_progress = progress();
  const std::uint64_t known_lines = current_progress.known_line_starts;
  completion->known_line_starts = known_lines;
  completion->indexed_line_starts = current_progress.indexed_line_starts;
  completion->line_count_exact = current_progress.line_count_exact;
  completion->index_complete = current_progress.index_complete;
  if (request.document_revision != document_revision_) {
    completion->document_revision = document_revision_;
    return SourceError::stale_revision;
  }
  if (request.kind == Request::Kind::source_bidi_refinement &&
      request.source_bidi_line.has_value()) {
    ViewLine view_line = std::move(*request.source_bidi_line);
    request.source_bidi_line.reset();
    bool bidi_cancelled = false;
    bool bidi_pending = false;
    bool visual_index_pending = false;
    (void)resolve_source_bidi_window(&view_line, request.request_id,
                                     &bidi_cancelled, &bidi_pending,
                                     &visual_index_pending);
    view_line.source_bidi_analysis_cancelled = bidi_cancelled;
    completion->source_bidi_refinement_pending = bidi_pending;
    completion->source_bidi_visual_index_pending = visual_index_pending;
    if (bidi_pending)
      request.source_bidi_line = std::move(view_line);
    else
      completion->lines.push_back(std::move(view_line));
    return SourceError::none;
  }
  if (request.first_line > known_lines && current_progress.line_count_exact)
    return SourceError::out_of_range;
  const std::uint64_t last_requested =
      request.first_line + static_cast<std::uint64_t>(request.line_count) - 1;
  const std::uint64_t completed_lines =
      current_progress.index_complete
          ? known_lines
          : (next_line_number_ == 0 ? 0 : next_line_number_ - 1);
  const bool current_row_is_placeholder =
      !current_progress.index_complete &&
      scan_offset_ >= current_line_start_ &&
      scan_offset_ - current_line_start_ > kMaximumLineBytes &&
      utf8_remaining_ == 0;
  const std::uint64_t last_line =
      current_progress.index_complete
          ? std::min(last_requested, known_lines)
          : last_requested;
  completion->range_complete = last_requested <= completed_lines ||
                               (current_progress.index_complete &&
                                last_line == known_lines);

  const auto anchor_after =
      std::upper_bound(anchors_.begin(), anchors_.end(), request.first_line,
                       [](std::uint64_t line, const Anchor &anchor) {
                         return line < anchor.line_number;
                       });
  if (anchor_after == anchors_.begin())
    return SourceError::io_error;
  const Anchor anchor = *(anchor_after - 1);
  if (!current_progress.index_complete &&
      request.first_line > current_progress.indexed_line_starts &&
      request.first_line - anchor.line_number > kSparseLineStride)
    return SourceError::out_of_range;
  auto oversized_after = std::lower_bound(
      oversized_lines_.begin(), oversized_lines_.end(), anchor.line_number,
      [](const OversizedLine &line, std::uint64_t number) {
        return line.line_number < number;
      });

  std::int32_t native_error = 0;
  std::uint64_t byte_offset = anchor.byte_offset;
  std::size_t current_bytes = 0;
  bool window_found = false;
  for (std::uint64_t line_number = anchor.line_number;; ++line_number) {
    if (oversized_after != oversized_lines_.end() &&
        oversized_after->line_number == line_number) {
      if (line_number >= request.first_line) {
        const OversizedLine indexed = *oversized_after;
        if (request.window_line == line_number) {
          std::string text;
          std::string shaping_context;
          std::uint32_t shaping_context_item_offset = 0;
          bool shaping_context_is_complete_paragraph = false;
          std::uint64_t actual_offset = 0;
          const SourceError window_error = read_line_window(
              indexed.byte_offset, indexed.byte_length, true,
              request.window_offset, &indexed.paragraph_summary, &text,
              &shaping_context,
              &shaping_context_item_offset,
              &shaping_context_is_complete_paragraph, &actual_offset,
              &native_error);
          if (large_document_profile_enabled())
            std::fprintf(stderr,
                         "plainroot-editor-large-profile "
                         "op=line-window-read line=%llu requested_offset=%llu "
                         "actual_offset=%llu bytes=%zu indexed=1 complete=%u "
                         "result=%d\n",
                         static_cast<unsigned long long>(line_number),
                         static_cast<unsigned long long>(request.window_offset),
                         static_cast<unsigned long long>(actual_offset),
                         text.size(), current_progress.index_complete ? 1U : 0U,
                         static_cast<int>(window_error));
          if (window_error != SourceError::none) {
            completion->native_error = native_error;
            completion->lines.clear();
            return window_error;
          }
          const std::size_t result_remaining =
              kMaximumResultBytes - current_bytes;
          if (text.size() > result_remaining ||
              shaping_context.size() > result_remaining - text.size()) {
            completion->lines.clear();
            return SourceError::result_too_large;
          }
          current_bytes += text.size() + shaping_context.size();
          ViewLine view_line;
          view_line.line_number = indexed.line_number;
          view_line.document_byte_offset = indexed.byte_offset;
          view_line.byte_length = indexed.byte_length;
          view_line.utf8 = std::move(text);
          view_line.windowed = true;
          view_line.window_offset = actual_offset;
          view_line.paragraph_summary = indexed.paragraph_summary;
          view_line.shaping_context_utf8 = std::move(shaping_context);
          view_line.shaping_context_item_offset = shaping_context_item_offset;
          view_line.shaping_context_is_complete_paragraph =
              shaping_context_is_complete_paragraph;
          if (request.kind == Request::Kind::source_bidi_refinement) {
            bool bidi_cancelled = false;
            bool bidi_pending = false;
            bool visual_index_pending = false;
            (void)resolve_source_bidi_window(&view_line, request.request_id,
                                             &bidi_cancelled, &bidi_pending,
                                             &visual_index_pending);
            view_line.source_bidi_analysis_cancelled = bidi_cancelled;
            completion->source_bidi_refinement_pending = bidi_pending;
            completion->source_bidi_visual_index_pending =
                visual_index_pending;
          } else if (needs_source_bidi_refinement(view_line)) {
            bool resolved_from_cache = false;
            if (cached_source_bidi_index_settled(view_line)) {
              bool bidi_cancelled = false;
              bool bidi_pending = false;
              bool visual_index_pending = false;
              const bool resolved = resolve_source_bidi_window(
                  &view_line, request.request_id, &bidi_cancelled,
                  &bidi_pending, &visual_index_pending);
              const bool visual_index_terminal =
                  view_line.source_bidi_global_navigation_terminal();
              resolved_from_cache = resolved && !bidi_pending &&
                                    !visual_index_pending &&
                                    view_line.source_bidi_window_resolved &&
                                    (view_line.source_bidi_global_navigation_resolved ||
                                     visual_index_terminal);
              if (large_document_profile_enabled())
                std::fprintf(stderr,
                             "plainroot-editor-large-profile "
                             "op=line-window-bidi-cache line=%llu "
                             "resolved=%u navigation=%u cancelled=%u\n",
                             static_cast<unsigned long long>(line_number),
                             resolved_from_cache ? 1U : 0U,
                             view_line.source_bidi_global_navigation_resolved
                                 ? 1U
                                 : 0U,
                             bidi_cancelled ? 1U : 0U);
              if (!resolved_from_cache && !visual_index_terminal) {
                view_line.source_bidi_window_resolved = false;
                view_line.source_bidi_visual_runs.clear();
                view_line.source_bidi_global_navigation_resolved = false;
                view_line.source_bidi_navigation_runs.clear();
              }
            }
            completion->source_bidi_refinement_pending = !resolved_from_cache;
          }
          completion->lines.push_back(std::move(view_line));
          window_found = true;
        } else {
          ViewLine placeholder;
          placeholder.line_number = indexed.line_number;
          placeholder.document_byte_offset = indexed.byte_offset;
          placeholder.byte_length = indexed.byte_length;
          placeholder.oversized = true;
          placeholder.paragraph_summary = indexed.paragraph_summary;
          completion->lines.push_back(std::move(placeholder));
        }
      }
      byte_offset = oversized_after->next_byte_offset;
      ++oversized_after;
      if (line_number == last_line)
        break;
      continue;
    }

    if (current_row_is_placeholder && line_number == next_line_number_) {
      if (line_number >= request.first_line) {
        const std::uint64_t scanned_line_bytes =
            scanned_current_line_bytes(scan_offset_, current_line_start_,
                                       pending_carriage_return_,
                                       utf8_remaining_);
        const ParagraphSummary partial_paragraph_summary =
            current_line_summary_builder_.finish(scanned_line_bytes);
        if (request.window_line == line_number &&
            request.window_offset < scanned_line_bytes) {
          std::string text;
          std::string shaping_context;
          std::uint32_t shaping_context_item_offset = 0;
          bool shaping_context_is_complete_paragraph = false;
          std::uint64_t actual_offset = 0;
          const SourceError window_error = read_line_window(
              current_line_start_, 0, false, request.window_offset,
              &partial_paragraph_summary,
              &text, &shaping_context,
              &shaping_context_item_offset,
              &shaping_context_is_complete_paragraph, &actual_offset,
              &native_error);
          if (large_document_profile_enabled())
            std::fprintf(stderr,
                         "plainroot-editor-large-profile "
                         "op=line-window-read line=%llu requested_offset=%llu "
                         "actual_offset=%llu bytes=%zu indexed=0 complete=%u "
                         "scanned_line_bytes=%llu result=%d\n",
                         static_cast<unsigned long long>(line_number),
                         static_cast<unsigned long long>(request.window_offset),
                         static_cast<unsigned long long>(actual_offset),
                         text.size(), current_progress.index_complete ? 1U : 0U,
                         static_cast<unsigned long long>(scanned_line_bytes),
                         static_cast<int>(window_error));
          if (window_error != SourceError::none) {
            completion->native_error = native_error;
            completion->lines.clear();
            return window_error;
          }
          ViewLine view_line;
          view_line.line_number = line_number;
          view_line.document_byte_offset = current_line_start_;
          view_line.utf8 = std::move(text);
          view_line.windowed = true;
          view_line.window_offset = actual_offset;
          view_line.paragraph_summary = partial_paragraph_summary;
          view_line.shaping_context_utf8 = std::move(shaping_context);
          view_line.shaping_context_item_offset = shaping_context_item_offset;
          view_line.shaping_context_is_complete_paragraph =
              shaping_context_is_complete_paragraph;
          completion->lines.push_back(std::move(view_line));
          window_found = true;
        } else {
          ViewLine placeholder;
          placeholder.line_number = line_number;
          placeholder.document_byte_offset = current_line_start_;
          placeholder.oversized = true;
          placeholder.paragraph_summary = partial_paragraph_summary;
          completion->lines.push_back(std::move(placeholder));
        }
      }
      break;
    }

    std::string text;
    std::uint64_t next_byte_offset = byte_offset;
    std::uint64_t line_byte_length = 0;
    bool oversized = false;
    bool line_complete = false;
    const SourceError error = read_line(
        byte_offset, &text, &next_byte_offset, &line_byte_length, &oversized,
        &line_complete, &native_error, line_number >= request.first_line);
    if (error != SourceError::none) {
      completion->native_error = native_error;
      completion->lines.clear();
      return error;
    }

    if (byte_offset == editable_->size_bytes() &&
        next_byte_offset == byte_offset && line_byte_length == 0 &&
        line_number > next_line_number_)
      break;

    if (!line_complete) {
      if (line_number < request.first_line) {
        completion->lines.clear();
        return SourceError::out_of_range;
      }
      ViewLine placeholder;
      placeholder.line_number = line_number;
      placeholder.document_byte_offset = byte_offset;
      placeholder.oversized = true;
      completion->lines.push_back(std::move(placeholder));
      break;
    }

    if (line_number >= request.first_line) {
      if (text.size() > kMaximumResultBytes - current_bytes) {
        text.clear();
        oversized = true;
      }
      current_bytes += text.size();
      ViewLine line;
      line.line_number = line_number;
      line.document_byte_offset = byte_offset;
      line.byte_length = line_byte_length;
      line.oversized = oversized;
      line.utf8 = std::move(text);
      completion->lines.push_back(std::move(line));
      if (request.window_line == line_number && !oversized)
        window_found = true;
    }
    byte_offset = next_byte_offset;
    if (line_number == last_line)
      break;
  }
  if (completion->lines.empty() ||
      (request.window_line != 0 && !window_found))
    return SourceError::out_of_range;
  return SourceError::none;
}

SourceError LargeDocumentSource::read_line(std::uint64_t byte_offset,
                                           std::string *line,
                                           std::uint64_t *next_byte_offset,
                                           std::uint64_t *line_byte_length,
                                           bool *oversized,
                                           bool *line_complete,
                                           std::int32_t *native_error,
                                           bool retain_text) {
  if (line == nullptr || next_byte_offset == nullptr ||
      line_byte_length == nullptr || oversized == nullptr ||
      line_complete == nullptr)
    return SourceError::io_error;
  line->clear();
  *line_byte_length = 0;
  *oversized = false;
  *line_complete = false;
  if (editable_ == nullptr || byte_offset > editable_->size_bytes())
    return SourceError::out_of_range;

  std::array<char, kScanChunkBytes> buffer{};
  std::uint64_t buffer_offset = byte_offset;
  bool pending_carriage_return = false;
  std::uint64_t carriage_return_offset = 0;
  std::uint32_t codepoint = 0;
  std::uint32_t minimum = 0;
  std::uint8_t remaining = 0;

  while (true) {
    std::size_t bytes_read = 0;
    if (buffer_offset == editable_->size_bytes()) {
      if (remaining != 0)
        return SourceError::invalid_text;
      *next_byte_offset = pending_carriage_return
                              ? carriage_return_offset + 1
                              : buffer_offset;
      *line_complete = true;
      return SourceError::none;
    }
    const SourceError read_error = editable_->read(
        buffer_offset, buffer, &bytes_read, native_error);
    if (read_error != SourceError::none || bytes_read == 0)
      return read_error == SourceError::none ? SourceError::io_error
                                             : read_error;

    for (std::size_t index = 0; index < bytes_read; ++index) {
      const auto value = static_cast<unsigned char>(buffer[index]);
      const std::uint64_t offset = buffer_offset + index;
      if (value == 0)
        return SourceError::invalid_text;
      if (!accept_utf8_byte(value, &codepoint, &minimum, &remaining))
        return SourceError::invalid_text;

      if (pending_carriage_return) {
        if (value == '\n') {
          *next_byte_offset = offset + 1;
          *line_complete = true;
          return SourceError::none;
        }
        *next_byte_offset = offset;
        *line_complete = true;
        return SourceError::none;
      }

      if (value == '\r') {
        pending_carriage_return = true;
        carriage_return_offset = offset;
      } else if (value == '\n') {
        *next_byte_offset = offset + 1;
        *line_complete = true;
        return SourceError::none;
      } else {
        if (*line_byte_length == std::numeric_limits<std::uint64_t>::max())
          return SourceError::io_error;
        ++*line_byte_length;
        if (*line_byte_length > kMaximumLineBytes) {
          *oversized = true;
          *next_byte_offset = offset + 1;
          return SourceError::none;
        }
        if (retain_text && !*oversized) {
          line->push_back(static_cast<char>(value));
        }
      }
    }
    buffer_offset += bytes_read;
  }
}

bool LargeDocumentSource::seek_absolute(std::uint64_t byte_offset,
                                        std::int32_t *native_error) {
  if (byte_offset >
      static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    return false;
  std::uint64_t position = 0;
  return reader_.seek(static_cast<std::int64_t>(byte_offset),
                      plainroot::core::stream::SeekOrigin::begin, position,
                      native_error) == PLAINROOT_CORE_STREAM_OK &&
         position == byte_offset;
}

} // namespace plainroot::editor::prototype
