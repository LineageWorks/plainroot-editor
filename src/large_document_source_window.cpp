#include "large_document_grapheme.hpp"
#include "large_document_profile.hpp"
#include "large_document_piece_table_prototype.hpp"
#include "large_document_shaping_window.hpp"
#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

#include <unicode/uchar.h>
#include <unicode/utf8.h>

namespace plainroot::editor::prototype {
namespace {

constexpr std::uint64_t kMaximumGraphemeContextBytes = 64 * 1024;
constexpr std::size_t kWindowLookaheadBytes = 64 * 1024;
constexpr std::size_t kBidiWindowLookaheadBytes = 32 * 1024;
constexpr std::size_t kMaximumShapingContextBytes = 160 * 1024;
constexpr std::size_t kMaximumBidiLookbackBytes =
    kMaximumShapingContextBytes - LargeDocumentSource::kMaximumLineBytes -
    kBidiWindowLookaheadBytes;
constexpr std::size_t kMaximumCompleteParagraphBytes = 256 * 1024;

bool latest_reset_pair(std::string_view prefix, std::size_t *offset) {
  if (offset == nullptr || prefix.size() > static_cast<std::size_t>(INT32_MAX))
    return false;
  const auto *bytes = reinterpret_cast<const std::uint8_t *>(prefix.data());
  const auto length = static_cast<std::int32_t>(prefix.size());
  std::int32_t cursor = 0;
  bool previous_was_reset = false;
  std::size_t latest = 0;
  bool found = false;
  while (cursor < length) {
    const std::int32_t codepoint_start = cursor;
    UChar32 codepoint = 0;
    U8_NEXT(bytes, cursor, length, codepoint);
    if (codepoint < 0)
      return false;
    const bool reset = detail::is_grapheme_context_reset(
        static_cast<std::uint32_t>(codepoint));
    if (reset && previous_was_reset) {
      latest = static_cast<std::size_t>(codepoint_start);
      found = true;
    }
    previous_was_reset = reset;
  }
  if (found)
    *offset = latest;
  return found;
}

bool latest_strong_bidi_codepoint(std::string_view prefix,
                                  std::size_t *offset) {
  if (offset == nullptr || prefix.size() > static_cast<std::size_t>(INT32_MAX))
    return false;
  const auto *bytes = reinterpret_cast<const std::uint8_t *>(prefix.data());
  const auto length = static_cast<std::int32_t>(prefix.size());
  std::int32_t cursor = 0;
  std::size_t latest = 0;
  bool found = false;
  while (cursor < length) {
    const std::int32_t codepoint_start = cursor;
    UChar32 codepoint = 0;
    U8_NEXT(bytes, cursor, length, codepoint);
    if (codepoint < 0)
      return false;
    const UCharDirection direction = u_charDirection(codepoint);
    if (direction == U_LEFT_TO_RIGHT || direction == U_RIGHT_TO_LEFT ||
        direction == U_RIGHT_TO_LEFT_ARABIC) {
      latest = static_cast<std::size_t>(codepoint_start);
      found = true;
    }
  }
  if (found)
    *offset = latest;
  return found;
}

void append_utf8_codepoint(std::uint32_t codepoint, std::string *text) {
  if (text == nullptr) return;
  if (codepoint <= 0x7f) {
    text->push_back(static_cast<char>(codepoint));
  } else if (codepoint <= 0x7ff) {
    text->push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
    text->push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
  } else if (codepoint <= 0xffff) {
    text->push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
    text->push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
    text->push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
  } else if (codepoint <= 0x10ffff) {
    text->push_back(static_cast<char>(0xf0 | (codepoint >> 18)));
    text->push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f)));
    text->push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
    text->push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
  }
}

}  // namespace

SourceError LargeDocumentSource::read_line_window(
    std::uint64_t line_start, std::uint64_t line_length,
    bool line_length_known, std::uint64_t requested_offset,
    const ParagraphSummary *paragraph_summary,
    std::string *text, std::string *shaping_context,
    std::uint32_t *shaping_context_item_offset,
    bool *shaping_context_is_complete_paragraph,
    std::uint64_t *actual_offset,
    std::int32_t *native_error) {
  if (text == nullptr || shaping_context == nullptr ||
      shaping_context_item_offset == nullptr ||
      shaping_context_is_complete_paragraph == nullptr ||
      actual_offset == nullptr || editable_ == nullptr)
    return SourceError::io_error;
  text->clear();
  shaping_context->clear();
  *shaping_context_item_offset = 0;
  *shaping_context_is_complete_paragraph = false;
  *actual_offset = 0;
  if (line_length_known && requested_offset > line_length)
    return SourceError::out_of_range;
  if (line_length_known && requested_offset == line_length) {
    *actual_offset = requested_offset;
    return SourceError::none;
  }
  const bool profile_line_window =
      line_length_known && line_length > kMaximumLineBytes &&
      large_document_profile_enabled();
  const auto profile_started =
      profile_line_window ? std::chrono::steady_clock::now()
                          : std::chrono::steady_clock::time_point{};
  double profile_alignment_ms = 0.0;

  const bool complete_paragraph_context =
      line_length_known && line_length <= kMaximumCompleteParagraphBytes;
  const bool simple_ltr_ascii_paragraph =
      line_length_known && paragraph_summary != nullptr &&
      paragraph_summary->kind == ParagraphSummaryKind::simple_ltr_ascii;
  const bool needs_bidi_context =
      !simple_ltr_ascii_paragraph && paragraph_summary != nullptr &&
      (paragraph_summary->base_direction == 1 ||
       paragraph_summary->base_direction == 2);

  std::uint64_t context_offset = 0;
  const std::uint64_t context_lookback_bytes =
      needs_bidi_context ? kMaximumBidiLookbackBytes
                         : kMaximumGraphemeContextBytes;
  if (!complete_paragraph_context && requested_offset > context_lookback_bytes)
    context_offset = requested_offset - context_lookback_bytes;
  while (context_offset > 0) {
    char byte = 0;
    std::size_t bytes_read = 0;
    const SourceError error =
        editable_->read(line_start + context_offset, std::span<char>(&byte, 1),
                        &bytes_read, native_error);
    if (error != SourceError::none)
      return error;
    if (bytes_read != 1)
      return SourceError::io_error;
    const auto value = static_cast<unsigned char>(byte);
    if ((value & 0xc0U) != 0x80U)
      break;
    --context_offset;
  }

  constexpr std::size_t kWindowBytes = kMaximumLineBytes;
  const std::uint64_t prefix_bytes = requested_offset - context_offset;
  const std::size_t lookahead_bytes =
      needs_bidi_context ? kBidiWindowLookaheadBytes
                         : kWindowLookaheadBytes;
  const std::size_t capacity = std::max(
      static_cast<std::size_t>(prefix_bytes) + kWindowBytes + lookahead_bytes,
      complete_paragraph_context ? static_cast<std::size_t>(line_length) : 0);
  std::vector<char> buffer;
  try {
    buffer.resize(capacity);
  } catch (...) {
    return SourceError::out_of_memory;
  }
  const std::uint64_t absolute_context_offset = line_start + context_offset;
  const std::uint64_t source_remaining =
      editable_->size_bytes() - absolute_context_offset;
  const std::uint64_t bytes_remaining =
      line_length_known ? line_length - context_offset : source_remaining;
  const std::size_t requested_bytes = static_cast<std::size_t>(
      std::min<std::uint64_t>(bytes_remaining, buffer.size()));
  std::size_t bytes_read = 0;
  const SourceError error =
      editable_->read(line_start + context_offset,
                      std::span<char>(buffer.data(), requested_bytes),
                      &bytes_read, native_error);
  if (error != SourceError::none)
    return error;
  if (bytes_read != requested_bytes)
    return SourceError::io_error;

  std::size_t valid_bytes = bytes_read;
  while (!LargeDocumentPieceTable::valid_utf8(
             std::string_view(buffer.data(), valid_bytes)) &&
         bytes_read - valid_bytes < 4)
    --valid_bytes;
  std::size_t content_bytes = valid_bytes;
  if (!line_length_known) {
    const std::string_view scanned(buffer.data(), valid_bytes);
    const std::size_t line_end = scanned.find_first_of("\r\n");
    if (line_end != std::string_view::npos)
      content_bytes = line_end;
  }
  const std::string_view available(buffer.data(), content_bytes);
  if (!LargeDocumentPieceTable::valid_utf8(available))
    return SourceError::invalid_text;
  if (available.find_first_of("\r\n") != std::string_view::npos)
    return SourceError::invalid_text;

  std::size_t prefix_size = static_cast<std::size_t>(prefix_bytes);
  while (prefix_size > 0 && prefix_size < content_bytes &&
         (static_cast<unsigned char>(buffer[prefix_size]) & 0xc0U) == 0x80U)
    --prefix_size;
  std::size_t segment_start_in_buffer = 0;
  if (context_offset != 0 && !complete_paragraph_context) {
    // Reset pairs let ordinary prose discard irrelevant shaping context. A
    // continuous joining run (for example, Arabic letters with a combining
    // mark after every letter) has no such pair. Keep the already bounded
    // lookback in that case; rejecting it would make a valid distant viewport
    // unavailable even though the full shaping input still fits the limit.
    (void)latest_reset_pair(available.substr(0, prefix_size),
                            &segment_start_in_buffer);
  }
  std::string bidi_seed;
  const std::size_t maximum_context_bytes =
      complete_paragraph_context ? kMaximumCompleteParagraphBytes
                                 : kMaximumShapingContextBytes;
  if (needs_bidi_context && context_offset != 0 &&
      !complete_paragraph_context) {
    std::size_t strong_context_start = 0;
    const bool has_strong_context = latest_strong_bidi_codepoint(
        available.substr(0, prefix_size), &strong_context_start);
    if (has_strong_context) {
      segment_start_in_buffer =
          std::min(segment_start_in_buffer, strong_context_start);
    } else if (paragraph_summary != nullptr &&
               paragraph_summary->last_strong_context_known &&
               paragraph_summary->last_strong_byte_offset < context_offset) {
      try {
        append_utf8_codepoint(paragraph_summary->last_strong_codepoint,
                              &bidi_seed);
      } catch (...) {
        return SourceError::out_of_memory;
      }
      if (bidi_seed.empty())
        return SourceError::invalid_text;
    }
  }
  if (needs_bidi_context && !complete_paragraph_context &&
      segment_start_in_buffer != 0) {
    // Keep the renderer's full edge-probe range before the selected context
    // boundary. A reset pair or the last strong bidi character can fall inside
    // a shaping cluster such as the `ffi` ligature, so using it as the exact
    // start would hide the earlier bytes from cluster alignment.
    segment_start_in_buffer -= std::min(
        detail::kShapingWindowProbePaddingBytes, segment_start_in_buffer);
    while (segment_start_in_buffer > 0 &&
           (static_cast<unsigned char>(
                available[segment_start_in_buffer]) &
            0xc0U) == 0x80U)
      --segment_start_in_buffer;
  }
  std::string_view segment = available.substr(segment_start_in_buffer);
  if (needs_bidi_context && !complete_paragraph_context &&
      (bidi_seed.size() > maximum_context_bytes ||
       segment.size() > maximum_context_bytes - bidi_seed.size())) {
    if (bidi_seed.size() > maximum_context_bytes)
      return SourceError::result_too_large;
    std::size_t bounded_bytes = maximum_context_bytes - bidi_seed.size();
    while (bounded_bytes > 0 &&
           !LargeDocumentPieceTable::valid_utf8(segment.substr(0,
                                                               bounded_bytes)))
      --bounded_bytes;
    segment = segment.substr(0, bounded_bytes);
  }
  if (bidi_seed.size() > maximum_context_bytes ||
      segment.size() > maximum_context_bytes - bidi_seed.size())
    return SourceError::result_too_large;
  const std::uint64_t segment_offset = context_offset + segment_start_in_buffer;
  const std::uint64_t requested_in_segment = requested_offset - segment_offset;
  std::size_t start_in_segment = 0;
  std::size_t end_in_segment = 0;
  std::uint64_t actual_start = 0;
  if (simple_ltr_ascii_paragraph) {
    // The indexed summary proves ASCII bytes are already grapheme boundaries.
    if (requested_in_segment > segment.size() ||
        requested_offset >
            std::numeric_limits<std::uint64_t>::max() - kWindowBytes)
      return SourceError::io_error;
    start_in_segment = static_cast<std::size_t>(requested_in_segment);
    actual_start = requested_offset;
    const std::uint64_t window_end_limit = std::min<std::uint64_t>(
        line_length_known ? line_length
                          : std::numeric_limits<std::uint64_t>::max(),
        actual_start + kWindowBytes);
    const std::uint64_t end_limit_in_segment =
        window_end_limit - segment_offset;
    if (end_limit_in_segment > segment.size())
      return SourceError::io_error;
    end_in_segment = static_cast<std::size_t>(end_limit_in_segment);
  } else {
    std::size_t window_start = 0;
    std::size_t window_end = 0;
    if (!detail::grapheme_window_boundaries(
            segment, static_cast<std::size_t>(requested_in_segment),
            kWindowBytes, &window_start, &window_end))
      return SourceError::invalid_text;
    start_in_segment = window_start;
    actual_start = segment_offset + start_in_segment;
    if (actual_start > requested_offset ||
        actual_start >
            std::numeric_limits<std::uint64_t>::max() - kWindowBytes)
      return SourceError::io_error;
    end_in_segment = window_end;
  }
  if (shaping_context_ != nullptr) {
    const std::uint32_t paragraph_direction =
        paragraph_summary != nullptr &&
                paragraph_summary->base_direction == 2
            ? PLAINROOT_RENDER_TEXT_RTL
            : PLAINROOT_RENDER_TEXT_LTR;
    const auto alignment_started =
        profile_line_window ? std::chrono::steady_clock::now()
                            : std::chrono::steady_clock::time_point{};
    const auto alignment = detail::align_shaping_window(
        shaping_context_.get(), segment, paragraph_direction,
        shaping_language_.c_str(), requested_in_segment, kWindowBytes,
        &start_in_segment, &end_in_segment);
    if (profile_line_window)
      profile_alignment_ms = std::chrono::duration<double, std::milli>(
                                 std::chrono::steady_clock::now() -
                                 alignment_started)
                                 .count();
    if (alignment == detail::ShapingWindowResult::window_too_large)
      return SourceError::result_too_large;
    if (alignment != detail::ShapingWindowResult::aligned)
      return SourceError::out_of_memory;
    actual_start = segment_offset + start_in_segment;
  }
  if (end_in_segment <= start_in_segment)
    return SourceError::result_too_large;

  try {
    text->assign(
        segment.substr(start_in_segment, end_in_segment - start_in_segment));
    shaping_context->clear();
    shaping_context->reserve(bidi_seed.size() + segment.size());
    shaping_context->append(bidi_seed);
    shaping_context->append(segment);
  } catch (...) {
    text->clear();
    shaping_context->clear();
    return SourceError::out_of_memory;
  }
  if (start_in_segment > std::numeric_limits<std::uint32_t>::max()) {
    text->clear();
    shaping_context->clear();
    return SourceError::result_too_large;
  }
  if (bidi_seed.size() >
      std::numeric_limits<std::uint32_t>::max() - start_in_segment) {
    text->clear();
    shaping_context->clear();
    return SourceError::result_too_large;
  }
  *shaping_context_item_offset = static_cast<std::uint32_t>(
      bidi_seed.size() + start_in_segment);
  *actual_offset = actual_start;
  *shaping_context_is_complete_paragraph = complete_paragraph_context &&
                                           segment_offset == 0 &&
                                           content_bytes == line_length;
  if (profile_line_window) {
    const double total_ms = std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() -
                                profile_started)
                                .count();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile "
                 "op=line-window-read-profile requested_offset=%llu "
                 "actual_offset=%llu text_bytes=%zu context_bytes=%zu "
                 "alignment_ms=%.3f total_ms=%.3f\n",
                 static_cast<unsigned long long>(requested_offset),
                 static_cast<unsigned long long>(actual_start), text->size(),
                 shaping_context->size(), profile_alignment_ms, total_ms);
  }
  return SourceError::none;
}

}  // namespace plainroot::editor::prototype
