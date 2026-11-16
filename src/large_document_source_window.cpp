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

struct PrefixContext final {
  std::size_t latest_reset_pair = 0;
  std::size_t latest_strong_bidi = 0;
  bool has_reset_pair = false;
  bool has_strong_bidi = false;
};

bool scan_prefix_context(std::string_view prefix, bool include_bidi,
                         PrefixContext *context) {
  if (context == nullptr ||
      prefix.size() > static_cast<std::size_t>(INT32_MAX))
    return false;
  *context = {};
  const auto *bytes = reinterpret_cast<const std::uint8_t *>(prefix.data());
  const auto length = static_cast<std::int32_t>(prefix.size());
  std::int32_t cursor = 0;
  bool previous_was_reset = false;
  while (cursor < length) {
    const std::int32_t codepoint_start = cursor;
    UChar32 codepoint = 0;
    U8_NEXT(bytes, cursor, length, codepoint);
    if (codepoint < 0)
      return false;
    const bool reset = detail::is_grapheme_context_reset(
        static_cast<std::uint32_t>(codepoint));
    if (reset && previous_was_reset) {
      context->latest_reset_pair = static_cast<std::size_t>(codepoint_start);
      context->has_reset_pair = true;
    }
    previous_was_reset = reset;
    if (include_bidi) {
      const UCharDirection direction = u_charDirection(codepoint);
      if (direction == U_LEFT_TO_RIGHT || direction == U_RIGHT_TO_LEFT ||
          direction == U_RIGHT_TO_LEFT_ARABIC) {
        context->latest_strong_bidi =
            static_cast<std::size_t>(codepoint_start);
        context->has_strong_bidi = true;
      }
    }
  }
  return true;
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

  const std::uint64_t context_lookback_bytes =
      needs_bidi_context ? kMaximumBidiLookbackBytes
                         : kMaximumGraphemeContextBytes;
  constexpr std::uint64_t kInitialContextLookbackBytes = 4 * 1024;
  constexpr std::size_t kWindowBytes = kMaximumLineBytes;
  const std::size_t lookahead_bytes =
      needs_bidi_context ? kBidiWindowLookaheadBytes
                         : kWindowLookaheadBytes;
  std::vector<char> buffer;
  std::uint64_t context_offset = 0;
  std::uint64_t lookback_bytes = complete_paragraph_context
                                     ? requested_offset
                                     : std::min<std::uint64_t>(
                                           requested_offset,
                                           kInitialContextLookbackBytes);
  std::size_t bytes_read = 0;
  std::size_t total_context_bytes_read = 0;
  std::size_t content_bytes = 0;
  std::size_t prefix_size = 0;
  std::string_view available;
  PrefixContext prefix_context;
  for (;;) {
    const std::uint64_t candidate_context_offset =
        complete_paragraph_context || requested_offset <= lookback_bytes
            ? 0
            : requested_offset - lookback_bytes;
    // Include enough bytes before the candidate offset to discard a partial
    // UTF-8 code point without a separate one-byte source read.
    const std::uint64_t read_offset =
        candidate_context_offset > 3 ? candidate_context_offset - 3 : 0;
    const std::uint64_t prefix_capacity = requested_offset - read_offset;
    if (prefix_capacity >
        std::numeric_limits<std::size_t>::max() - kWindowBytes -
            lookahead_bytes)
      return SourceError::result_too_large;
    const std::size_t capacity = std::max(
        static_cast<std::size_t>(prefix_capacity) + kWindowBytes +
            lookahead_bytes,
        complete_paragraph_context ? static_cast<std::size_t>(line_length)
                                   : 0);
    try {
      buffer.resize(capacity);
    } catch (...) {
      return SourceError::out_of_memory;
    }

    const std::uint64_t absolute_read_offset = line_start + read_offset;
    const std::uint64_t source_remaining =
        editable_->size_bytes() - absolute_read_offset;
    const std::uint64_t bytes_remaining =
        line_length_known ? line_length - read_offset : source_remaining;
    const std::size_t requested_bytes = static_cast<std::size_t>(
        std::min<std::uint64_t>(bytes_remaining, buffer.size()));
    bytes_read = 0;
    const SourceError error =
        editable_->read(absolute_read_offset,
                        std::span<char>(buffer.data(), requested_bytes),
                        &bytes_read, native_error);
    if (error != SourceError::none)
      return error;
    if (bytes_read != requested_bytes)
      return SourceError::io_error;
    if (requested_bytes >
        std::numeric_limits<std::size_t>::max() - total_context_bytes_read)
      return SourceError::result_too_large;
    total_context_bytes_read += requested_bytes;

    std::size_t leading_partial_bytes = 0;
    while (read_offset != 0 && leading_partial_bytes < bytes_read &&
           (static_cast<unsigned char>(buffer[leading_partial_bytes]) &
            0xc0U) == 0x80U)
      ++leading_partial_bytes;
    context_offset = read_offset + leading_partial_bytes;

    std::size_t valid_content_bytes = bytes_read - leading_partial_bytes;
    while (!LargeDocumentPieceTable::valid_utf8(std::string_view(
               buffer.data() + leading_partial_bytes, valid_content_bytes)) &&
           bytes_read - leading_partial_bytes - valid_content_bytes < 4)
      --valid_content_bytes;
    content_bytes = valid_content_bytes;
    if (!line_length_known) {
      const std::string_view scanned(buffer.data() + leading_partial_bytes,
                                     valid_content_bytes);
      const std::size_t line_end = scanned.find_first_of("\r\n");
      if (line_end != std::string_view::npos)
        content_bytes = line_end;
    }

    available = std::string_view(buffer.data() + leading_partial_bytes,
                                 content_bytes);
    if (!LargeDocumentPieceTable::valid_utf8(available))
      return SourceError::invalid_text;
    if (available.find_first_of("\r\n") != std::string_view::npos)
      return SourceError::invalid_text;

    if (requested_offset < context_offset)
      return SourceError::io_error;
    const std::uint64_t prefix_bytes = requested_offset - context_offset;
    if (prefix_bytes > content_bytes)
      return SourceError::io_error;
    prefix_size = static_cast<std::size_t>(prefix_bytes);
    while (prefix_size > 0 && prefix_size < content_bytes &&
           (static_cast<unsigned char>(available[prefix_size]) & 0xc0U) ==
               0x80U)
      --prefix_size;

    prefix_context = {};
    if (context_offset != 0 && !complete_paragraph_context &&
        !scan_prefix_context(available.substr(0, prefix_size),
                             needs_bidi_context, &prefix_context))
      return SourceError::invalid_text;

    const bool strong_context_available =
        !needs_bidi_context || prefix_context.has_strong_bidi ||
        (paragraph_summary != nullptr &&
         paragraph_summary->last_strong_context_known &&
         paragraph_summary->last_strong_byte_offset < context_offset);
    std::size_t context_start = prefix_context.latest_reset_pair;
    if (needs_bidi_context && prefix_context.has_strong_bidi)
      context_start = std::min(context_start,
                               prefix_context.latest_strong_bidi);
    const bool sufficient_context =
        context_offset == 0 ||
        (prefix_context.has_reset_pair && strong_context_available &&
         context_start >= detail::kShapingWindowProbePaddingBytes);
    if (complete_paragraph_context || context_offset == 0 ||
        sufficient_context || lookback_bytes >= context_lookback_bytes)
      break;
    lookback_bytes = std::min<std::uint64_t>(
        context_lookback_bytes, lookback_bytes * 2);
  }

  std::size_t segment_start_in_buffer = 0;
  if (prefix_context.has_reset_pair)
    segment_start_in_buffer = prefix_context.latest_reset_pair;
  std::string bidi_seed;
  const std::size_t maximum_context_bytes =
      complete_paragraph_context ? kMaximumCompleteParagraphBytes
                                 : kMaximumShapingContextBytes;
  if (needs_bidi_context && context_offset != 0 &&
      !complete_paragraph_context) {
    if (prefix_context.has_strong_bidi) {
      segment_start_in_buffer =
          std::min(segment_start_in_buffer,
                   prefix_context.latest_strong_bidi);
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
                 "context_bytes_read_total=%zu context_lookback_bytes=%llu "
                 "alignment_ms=%.3f total_ms=%.3f\n",
                 static_cast<unsigned long long>(requested_offset),
                 static_cast<unsigned long long>(actual_start), text->size(),
                 shaping_context->size(), total_context_bytes_read,
                 static_cast<unsigned long long>(lookback_bytes),
                 profile_alignment_ms, total_ms);
  }
  return SourceError::none;
}

}  // namespace plainroot::editor::prototype
