#include "large_document_shaping_window.hpp"

#include <algorithm>
#include <limits>
#include <memory>
#include <vector>

#include <unicode/utf8.h>

namespace plainroot::editor::prototype::detail {
namespace {

struct LayoutDeleter final {
  void operator()(plainroot_render_text_layout *layout) const {
    plainroot_render_text_layout_destroy(layout);
  }
};

using Layout = std::unique_ptr<plainroot_render_text_layout, LayoutDeleter>;

bool renderable_codepoint(UChar32 codepoint) {
  return codepoint >= 0x20 && !(codepoint >= 0x7f && codepoint <= 0x9f) &&
         codepoint != 0x2028 && codepoint != 0x2029;
}

bool append_full_run_boundaries(
    const plainroot_render_text_context *context, std::string_view text,
    std::size_t run_start, std::size_t run_end,
    std::uint32_t paragraph_direction, const char *language,
    std::vector<std::size_t> *boundaries) {
  if (boundaries == nullptr || run_start > run_end || run_end > text.size())
    return false;
  if (run_start == run_end)
    return true;
  if (run_end - run_start > UINT32_MAX)
    return false;

  plainroot_render_text_layout_options_v2 options{};
  options.struct_size = sizeof(options);
  options.base.struct_size = sizeof(options.base);
  options.base.utf8 = text.data() + run_start;
  options.base.utf8_length = static_cast<std::uint32_t>(run_end - run_start);
  options.base.font_size = 16.0F;
  options.base.direction = paragraph_direction;
  options.base.language =
      language != nullptr && language[0] != '\0' ? language : "und";
  options.font_weight = 400.0F;
  Layout layout(plainroot_render_text_layout_create_v2(context, &options));
  if (layout == nullptr)
    return false;

  try {
    boundaries->push_back(run_start);
    boundaries->push_back(run_end);
    for (std::size_t index = 0;
         index < plainroot_render_text_layout_glyph_count(layout.get());
         ++index) {
      plainroot_render_text_glyph_v1 glyph{};
      glyph.struct_size = sizeof(glyph);
      if (!plainroot_render_text_layout_glyph_v1(layout.get(), index, &glyph) ||
          glyph.cluster > run_end - run_start)
        return false;
      boundaries->push_back(run_start + glyph.cluster);
    }
  } catch (...) {
    return false;
  }
  return true;
}

bool append_run_boundaries(const plainroot_render_text_context *context,
                           std::string_view text, std::size_t run_start,
                           std::size_t run_end, std::size_t probe_start,
                           std::size_t probe_end,
                           std::uint32_t paragraph_direction,
                           const char *language,
                           std::vector<std::size_t> *boundaries) {
  if (boundaries == nullptr || run_start > run_end || run_end > text.size() ||
      probe_start > probe_end || probe_end > text.size())
    return false;
  if (run_start == run_end) {
    boundaries->push_back(run_start);
    return true;
  }

  boundaries->push_back(run_start);
  boundaries->push_back(run_end);
  const std::size_t item_start = std::max(run_start, probe_start);
  const std::size_t item_end = std::min(run_end, probe_end);
  if (item_start >= item_end)
    return true;
  if (run_end - run_start > UINT32_MAX || item_end - item_start > UINT32_MAX)
    return false;

  plainroot_render_text_layout_options_v8 options{};
  options.struct_size = sizeof(options);
  options.base.struct_size = sizeof(options.base);
  options.base.base.struct_size = sizeof(options.base.base);
  options.base.base.utf8 = text.data() + item_start;
  options.base.base.utf8_length =
      static_cast<std::uint32_t>(item_end - item_start);
  options.base.base.font_size = 16.0F;
  options.base.base.direction = paragraph_direction;
  options.base.base.language =
      language != nullptr && language[0] != '\0' ? language : "und";
  options.base.font_weight = 400.0F;
  options.bidi_context_utf8 = text.data() + run_start;
  options.bidi_context_utf8_length =
      static_cast<std::uint32_t>(run_end - run_start);
  options.item_offset = static_cast<std::uint32_t>(item_start - run_start);
  options.paragraph_direction =
      paragraph_direction == PLAINROOT_RENDER_TEXT_RTL
          ? PLAINROOT_RENDER_TEXT_PARAGRAPH_DIRECTION_RTL
          : PLAINROOT_RENDER_TEXT_PARAGRAPH_DIRECTION_LTR;

  Layout layout(plainroot_render_text_layout_create_v8(context, &options));
  if (layout != nullptr) {
    std::vector<std::size_t> local_boundaries;
    try {
      local_boundaries.reserve(
          plainroot_render_text_layout_glyph_count(layout.get()));
      for (std::size_t index = 0;
           index < plainroot_render_text_layout_glyph_count(layout.get());
           ++index) {
        plainroot_render_text_glyph_v1 glyph{};
        glyph.struct_size = sizeof(glyph);
        if (!plainroot_render_text_layout_glyph_v1(layout.get(), index,
                                                   &glyph) ||
            glyph.cluster > item_end - item_start)
          return append_full_run_boundaries(
              context, text, run_start, run_end, paragraph_direction, language,
              boundaries);
        local_boundaries.push_back(item_start + glyph.cluster);
      }
      boundaries->insert(boundaries->end(), local_boundaries.begin(),
                         local_boundaries.end());
      return true;
    } catch (...) {
      return append_full_run_boundaries(
          context, text, run_start, run_end, paragraph_direction, language,
          boundaries);
    }
  }

  // A local item can begin inside a glyph cluster even when its surrounding
  // context is valid. Retry the full run in that uncommon case so the fallback
  // remains exact for unusually long clusters or shaping sequences.
  return append_full_run_boundaries(context, text, run_start, run_end,
                                    paragraph_direction, language, boundaries);
}

std::size_t boundary_before(const std::vector<std::size_t> &boundaries,
                            std::size_t offset) {
  const auto after =
      std::upper_bound(boundaries.begin(), boundaries.end(), offset);
  return after == boundaries.begin() ? 0 : *std::prev(after);
}

std::size_t boundary_after(const std::vector<std::size_t> &boundaries,
                           std::size_t offset) {
  const auto at_or_after =
      std::lower_bound(boundaries.begin(), boundaries.end(), offset);
  return at_or_after == boundaries.end() ? boundaries.back() : *at_or_after;
}

} // namespace

ShapingWindowResult
align_shaping_window(const plainroot_render_text_context *context,
                     std::string_view text, std::uint32_t paragraph_direction,
                     const char *language, std::size_t requested_offset,
                     std::size_t maximum_window_bytes,
                     std::size_t *window_start, std::size_t *window_end) {
  if (context == nullptr || text.empty() || window_start == nullptr ||
      window_end == nullptr ||
      text.size() > static_cast<std::size_t>(INT32_MAX) ||
      requested_offset >= text.size() || maximum_window_bytes == 0 ||
      *window_start > requested_offset || *window_end <= requested_offset ||
      *window_end > text.size() ||
      (paragraph_direction != PLAINROOT_RENDER_TEXT_LTR &&
       paragraph_direction != PLAINROOT_RENDER_TEXT_RTL))
    return ShapingWindowResult::layout_failed;

  try {
    std::vector<std::size_t> boundaries;
    boundaries.push_back(0);

    const std::size_t start_padding =
        std::min(kShapingWindowProbePaddingBytes, *window_start);
    std::size_t start_probe_start = *window_start - start_padding;
    const std::size_t start_probe_end =
        *window_start +
        std::min(kShapingWindowProbePaddingBytes, text.size() - *window_start);
    const std::size_t end_padding =
        std::min(kShapingWindowProbePaddingBytes, text.size() - *window_end);
    std::size_t end_probe_start = *window_end - end_padding;
    std::size_t end_probe_end = *window_end + end_padding;
    const auto *bytes = reinterpret_cast<const std::uint8_t *>(text.data());
    while (start_probe_start > 0 &&
           (static_cast<unsigned char>(text[start_probe_start]) & 0xc0U) ==
               0x80U)
      --start_probe_start;
    std::size_t aligned_start_probe_end = start_probe_end;
    while (aligned_start_probe_end < text.size() &&
           (static_cast<unsigned char>(text[aligned_start_probe_end]) &
            0xc0U) == 0x80U)
      ++aligned_start_probe_end;
    while (end_probe_start > 0 && end_probe_start < text.size() &&
           (static_cast<unsigned char>(text[end_probe_start]) & 0xc0U) ==
               0x80U)
      --end_probe_start;
    while (end_probe_end < text.size() &&
           (static_cast<unsigned char>(text[end_probe_end]) & 0xc0U) == 0x80U)
      ++end_probe_end;
    const auto append_run_probe_boundaries =
        [&](std::size_t run_start, std::size_t run_end) {
          // Runs separated by a control already have safe boundaries at both
          // ends. Only the run containing a requested edge can change where
          // that edge must move to avoid splitting a shaped cluster. Shaping
          // every short run in the padding is needlessly expensive for
          // tab-heavy long lines.
          const bool contains_start_edge =
              run_start < *window_start && *window_start < run_end;
          const bool contains_end_edge =
              run_start < *window_end && *window_end < run_end;
          if (!contains_start_edge && !contains_end_edge) {
            boundaries.push_back(run_start);
            boundaries.push_back(run_end);
            return true;
          }
          if (contains_start_edge && contains_end_edge)
            return append_run_boundaries(
                context, text, run_start, run_end, start_probe_start,
                end_probe_end, paragraph_direction, language, &boundaries);
          if (contains_start_edge)
            return append_run_boundaries(
                context, text, run_start, run_end, start_probe_start,
                aligned_start_probe_end, paragraph_direction, language,
                &boundaries);
          return append_run_boundaries(
              context, text, run_start, run_end, end_probe_start,
              end_probe_end, paragraph_direction, language, &boundaries);
        };

    const auto length = static_cast<std::int32_t>(text.size());
    std::int32_t cursor = 0;
    std::size_t run_start = 0;
    while (cursor < length) {
      const std::int32_t codepoint_start = cursor;
      UChar32 codepoint = 0;
      U8_NEXT(bytes, cursor, length, codepoint);
      if (codepoint < 0)
        return ShapingWindowResult::layout_failed;
      if (renderable_codepoint(codepoint))
        continue;

      const std::size_t control_start =
          static_cast<std::size_t>(codepoint_start);
      const std::size_t control_end = static_cast<std::size_t>(cursor);
      if (!append_run_probe_boundaries(run_start, control_start))
        return ShapingWindowResult::layout_failed;
      boundaries.push_back(control_start);
      boundaries.push_back(control_end);
      run_start = control_end;
    }
    if (!append_run_probe_boundaries(run_start, text.size()))
      return ShapingWindowResult::layout_failed;

    boundaries.push_back(text.size());
    std::sort(boundaries.begin(), boundaries.end());
    boundaries.erase(std::unique(boundaries.begin(), boundaries.end()),
                     boundaries.end());

    std::size_t start = boundary_before(boundaries, *window_start);
    std::size_t end = boundary_before(boundaries, *window_end);
    if (end <= requested_offset)
      end = boundary_after(boundaries, requested_offset);
    if (start > requested_offset || end <= requested_offset || end <= start)
      return ShapingWindowResult::window_too_large;

    if (end - start > maximum_window_bytes) {
      const std::size_t end_limit = start + maximum_window_bytes;
      end = boundary_before(boundaries, end_limit);
      if (end <= requested_offset)
        end = boundary_after(boundaries, requested_offset);
      if (end - start > maximum_window_bytes)
        return ShapingWindowResult::window_too_large;
    }

    *window_start = start;
    *window_end = end;
    return ShapingWindowResult::aligned;
  } catch (...) {
    return ShapingWindowResult::layout_failed;
  }
}

} // namespace plainroot::editor::prototype::detail
