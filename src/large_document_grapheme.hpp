#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace plainroot::editor::prototype::detail {

bool grapheme_boundaries(std::string_view utf8,
                         std::vector<std::size_t> *boundaries);
bool adjacent_grapheme_boundary(std::string_view utf8, std::size_t offset,
                                int direction, std::size_t *boundary);
bool nearest_grapheme_boundary(std::string_view utf8, std::size_t offset,
                               std::size_t *boundary);
bool is_grapheme_context_reset(std::uint32_t codepoint);

}  // namespace plainroot::editor::prototype::detail
