#pragma once

#include <plainroot/render/text.h>

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace plainroot::editor::prototype::detail {

enum class ShapingWindowResult { aligned, window_too_large, layout_failed };

inline constexpr std::size_t kShapingWindowProbePaddingBytes = 1024;

/* Aligns the visible range to complete glyph clusters produced by the active
 * renderer context. The source text stays bounded; shaping context is supplied
 * separately by the source reader. */
ShapingWindowResult
align_shaping_window(const plainroot_render_text_context *context,
                     std::string_view text, std::uint32_t paragraph_direction,
                     const char *language, std::size_t requested_offset,
                     std::size_t maximum_window_bytes,
                     std::size_t *window_start, std::size_t *window_end);

} // namespace plainroot::editor::prototype::detail
