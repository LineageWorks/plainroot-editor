#include "large_document_session_prototype.hpp"

#include <algorithm>
#include <limits>

namespace plainroot::editor::prototype {
namespace {

constexpr std::string_view kElision = "\xe2\x80\xa6";
constexpr std::size_t kMaximumWindowBytes = 480;
constexpr std::size_t kWindowStepBytes = kMaximumWindowBytes / 2;

bool is_utf8_continuation(char value) {
  return (static_cast<unsigned char>(value) & 0xc0U) == 0x80U;
}

std::size_t aligned_start(std::string_view text, std::size_t offset) {
  offset = std::min(offset, text.size());
  while (offset > 0 && offset < text.size() &&
         is_utf8_continuation(text[offset]))
    --offset;
  return offset;
}

std::size_t aligned_end(std::string_view text, std::size_t offset) {
  offset = std::min(offset, text.size());
  while (offset > 0 && offset < text.size() &&
         is_utf8_continuation(text[offset]))
    --offset;
  return offset;
}

bool add_document_offset(std::uint64_t base, std::size_t delta,
                         std::uint64_t *result) {
  if (result == nullptr || static_cast<std::uint64_t>(delta) >
          std::numeric_limits<std::uint64_t>::max() - base)
    return false;
  *result = base + static_cast<std::uint64_t>(delta);
  return true;
}

std::size_t prefix_marker_bytes(const ViewLine &line) {
  return !line.oversized && line.viewport_byte_offset != 0
             ? kElision.size()
             : 0;
}

std::size_t suffix_marker_bytes(const ViewLine &line) {
  return !line.oversized &&
                 line.viewport_byte_offset + line.viewport_byte_length <
                     line.utf8.size()
             ? kElision.size()
             : 0;
}

std::size_t display_bytes(const ViewLine &line) {
  if (line.oversized) return kElision.size();
  return prefix_marker_bytes(line) + line.viewport_byte_length +
         suffix_marker_bytes(line);
}

bool build_text(std::vector<ViewLine> *lines, std::string *text) {
  if (lines == nullptr || text == nullptr) return false;
  std::size_t total = lines->empty() ? 0 : lines->size() - 1;
  for (auto &line : *lines) {
    if (line.oversized) {
      line.viewport_byte_offset = 0;
      line.viewport_byte_length = 0;
    } else {
      line.viewport_byte_offset =
          aligned_start(line.utf8, line.viewport_byte_offset);
      if (line.utf8.size() <= kMaximumWindowBytes) {
        line.viewport_byte_offset = 0;
        line.viewport_byte_length = line.utf8.size();
      } else {
        if (line.viewport_byte_offset >
            line.utf8.size() - kMaximumWindowBytes)
          line.viewport_byte_offset =
              aligned_start(line.utf8, line.utf8.size() - kMaximumWindowBytes);
        std::size_t end = std::min(line.utf8.size(),
                                   line.viewport_byte_offset +
                                       kMaximumWindowBytes);
        end = aligned_end(line.utf8, end);
        if (end == line.viewport_byte_offset) {
          end = std::min(line.utf8.size(), line.viewport_byte_offset + 4);
          while (end < line.utf8.size() && is_utf8_continuation(line.utf8[end]))
            ++end;
        }
        line.viewport_byte_length = end - line.viewport_byte_offset;
      }
    }
    const std::size_t size = display_bytes(line);
    if (size > LargeDocumentSession::kMaximumViewportTextBytes - total)
      return false;
    total += size;
  }

  try {
    std::string result;
    result.reserve(total);
    for (std::size_t index = 0; index < lines->size(); ++index) {
      if (index != 0) result.push_back('\n');
      const auto &line = (*lines)[index];
      if (line.oversized) {
        result.append(kElision);
        continue;
      }
      if (line.viewport_byte_offset != 0) result.append(kElision);
      result.append(line.utf8, line.viewport_byte_offset,
                    line.viewport_byte_length);
      if (suffix_marker_bytes(line) != 0) result.append(kElision);
    }
    text->swap(result);
    return true;
  } catch (...) {
    return false;
  }
}

}  // namespace

bool LargeDocumentSession::rebuild_viewport_text() {
  return build_text(&lines_, &viewport_text_);
}

bool LargeDocumentSession::map_view_offset(
    std::size_t view_offset, std::uint64_t *document_offset) const {
  if (document_offset == nullptr || lines_.empty()) return false;
  view_offset = std::min(view_offset, viewport_text_.size());
  std::size_t line_view_start = 0;
  for (std::size_t index = 0; index < lines_.size(); ++index) {
    auto &line = lines_[index];
    const std::size_t prefix = prefix_marker_bytes(line);
    const std::size_t content_start = line_view_start + prefix;
    const std::size_t content_end = content_start + line.viewport_byte_length;
    const std::size_t line_view_end = line_view_start + display_bytes(line);

    if (line.oversized) {
      if (view_offset == line_view_start) {
        *document_offset = line.document_byte_offset;
        return true;
      }
      if (view_offset == line_view_end) {
        if (line.byte_length == 0) return false;
        if (line.byte_length > std::numeric_limits<std::uint64_t>::max() -
                                   line.document_byte_offset)
          return false;
        return add_document_offset(line.document_byte_offset, line.byte_length,
                                  document_offset);
      }
      if (index + 1 < lines_.size()) line_view_start = line_view_end + 1;
      continue;
    }

    if (view_offset < content_start) {
      return add_document_offset(line.document_byte_offset,
                                 line.viewport_byte_offset, document_offset);
    }
    if (view_offset <= content_end) {
      const auto byte_delta = view_offset - content_start;
      std::uint64_t window_start = 0;
      return add_document_offset(line.document_byte_offset,
                                 line.viewport_byte_offset, &window_start) &&
             add_document_offset(window_start, byte_delta, document_offset);
    }
    if (view_offset < line_view_end) {
      std::uint64_t window_start = 0;
      return add_document_offset(line.document_byte_offset,
                                 line.viewport_byte_offset, &window_start) &&
             add_document_offset(window_start, line.viewport_byte_length,
                                 document_offset);
    }
    if (view_offset == line_view_end) {
      if (suffix_marker_bytes(line) != 0) {
        std::uint64_t window_start = 0;
        return add_document_offset(line.document_byte_offset,
                                   line.viewport_byte_offset, &window_start) &&
               add_document_offset(window_start, line.viewport_byte_length,
                                   document_offset);
      }
      return add_document_offset(line.document_byte_offset, line.utf8.size(),
                                 document_offset);
    }
    if (index + 1 < lines_.size()) {
      const std::size_t next_line_start = line_view_end + 1;
      if (view_offset == next_line_start) {
        *document_offset = lines_[index + 1].document_byte_offset;
        return true;
      }
      line_view_start = next_line_start;
    }
  }

  const auto &last = lines_.back();
  if (last.oversized) {
    *document_offset = last.document_byte_offset;
    return false;
  }
  return add_document_offset(last.document_byte_offset, last.utf8.size(),
                             document_offset);
}

bool LargeDocumentSession::map_document_offset(
    std::uint64_t document_offset, std::size_t *view_offset) const {
  if (view_offset == nullptr || lines_.empty()) return false;
  std::size_t line_view_start = 0;
  for (std::size_t index = 0; index < lines_.size(); ++index) {
    const auto &line = lines_[index];
    std::uint64_t line_end = 0;
    if (!line.oversized &&
        add_document_offset(line.document_byte_offset, line.utf8.size(),
                            &line_end) &&
        document_offset >= line.document_byte_offset &&
        document_offset <= line_end) {
      std::uint64_t window_start = 0;
      std::uint64_t window_end = 0;
      if (!add_document_offset(line.document_byte_offset,
                               line.viewport_byte_offset, &window_start) ||
          !add_document_offset(window_start, line.viewport_byte_length,
                               &window_end))
        return false;
      if (document_offset < window_start || document_offset > window_end)
        return false;
      *view_offset = line_view_start + prefix_marker_bytes(line) +
                     static_cast<std::size_t>(document_offset - window_start);
      return true;
    }
    if (line.oversized && document_offset == line.document_byte_offset) {
      *view_offset = line_view_start;
      return true;
    }
    line_view_start += display_bytes(line);
    if (index + 1 < lines_.size()) ++line_view_start;
  }
  return false;
}

bool LargeDocumentSession::edit_touches_oversized_placeholder(
    std::size_t begin, std::size_t end) const {
  std::size_t line_view_start = 0;
  for (std::size_t index = 0; index < lines_.size(); ++index) {
    const auto &line = lines_[index];
    const std::size_t line_view_end = line_view_start + display_bytes(line);
    if (line.oversized) {
      if (begin == end) {
        if (begin >= line_view_start && begin <= line_view_end) return true;
      } else if (begin < line_view_end && end > line_view_start) {
        return true;
      }
    }
    line_view_start = line_view_end + (index + 1 < lines_.size() ? 1 : 0);
  }
  return false;
}

bool LargeDocumentSession::edit_touches_viewport_marker(
    std::size_t begin, std::size_t end) const {
  std::size_t line_view_start = 0;
  for (std::size_t index = 0; index < lines_.size(); ++index) {
    const auto &line = lines_[index];
    if (!line.oversized) {
      const std::size_t prefix_end =
          line_view_start + prefix_marker_bytes(line);
      const std::size_t suffix_start =
          prefix_end + line.viewport_byte_length;
      const std::size_t suffix_end =
          suffix_start + suffix_marker_bytes(line);
      const auto touches = [begin, end](std::size_t marker_start,
                                        std::size_t marker_end) {
        if (marker_start == marker_end) return false;
        if (begin == end)
          return begin > marker_start && begin < marker_end;
        return begin < marker_end && end > marker_start;
      };
      if (touches(line_view_start, prefix_end) ||
          touches(suffix_start, suffix_end))
        return true;
    }
    line_view_start += display_bytes(line);
    if (index + 1 < lines_.size()) ++line_view_start;
  }
  return false;
}

bool LargeDocumentSession::update_viewport(const ViewCompletion &completion,
                                           bool append) {
  if (completion.error != SourceError::none || completion.lines.empty())
    return false;
  try {
    std::vector<ViewLine> next_lines;
    if (append) {
      next_lines = lines_;
    } else {
      for (auto line : completion.lines) {
        const auto previous = std::find_if(
            lines_.begin(), lines_.end(), [&line](const ViewLine &candidate) {
              return candidate.line_number == line.line_number;
            });
        if (previous != lines_.end() && !line.oversized &&
            !previous->oversized)
          line.viewport_byte_offset = previous->viewport_byte_offset;
        next_lines.push_back(std::move(line));
      }
    }
    if (append)
      next_lines.insert(next_lines.end(), completion.lines.begin(),
                        completion.lines.end());

    std::string next_text;
    if (!build_text(&next_lines, &next_text)) return false;
    lines_.swap(next_lines);
    viewport_text_.swap(next_text);
    selection_.anchor = std::min(selection_.anchor, viewport_text_.size());
    selection_.cursor = std::min(selection_.cursor, viewport_text_.size());
    return true;
  } catch (...) {
    return false;
  }
}

bool LargeDocumentSession::pan_line_window(Selection selection,
                                           bool physical_right, bool rtl) {
  if (lines_.empty() || pending_operation_id_ != 0 || pending_save_id_ != 0 ||
      selection.anchor != selection.cursor)
    return false;
  std::uint64_t document_offset = 0;
  if (!map_view_offset(selection.cursor, &document_offset)) return false;

  for (std::size_t index = 0; index < lines_.size(); ++index) {
    auto &line = lines_[index];
    std::uint64_t line_end = 0;
    if (line.oversized ||
        !add_document_offset(line.document_byte_offset, line.utf8.size(),
                             &line_end) ||
        document_offset < line.document_byte_offset ||
        document_offset > line_end)
      continue;
    const std::size_t caret = static_cast<std::size_t>(
        document_offset - line.document_byte_offset);
    const std::size_t window_begin = line.viewport_byte_offset;
    const std::size_t window_end = window_begin + line.viewport_byte_length;
    const bool logical_forward = physical_right != rtl;
    if (logical_forward) {
      if (caret < window_end || window_end >= line.utf8.size()) return false;
      const std::size_t desired = std::min(
          caret > kWindowStepBytes ? caret - kWindowStepBytes : 0,
          line.utf8.size() - kMaximumWindowBytes);
      line.viewport_byte_offset = aligned_start(line.utf8, desired);
    } else {
      if (caret > window_begin || window_begin == 0) return false;
      const std::size_t desired = window_begin > kWindowStepBytes
                                      ? window_begin - kWindowStepBytes
                                      : 0;
      line.viewport_byte_offset = aligned_start(line.utf8, desired);
    }
    if (line.viewport_byte_offset == window_begin) return false;
    if (!rebuild_viewport_text()) {
      line.viewport_byte_offset = window_begin;
      (void)rebuild_viewport_text();
      return false;
    }
    std::size_t mapped = 0;
    if (!map_document_offset(document_offset, &mapped)) {
      lines_[index].viewport_byte_offset = window_begin;
      (void)rebuild_viewport_text();
      return false;
    }
    selection_ = {mapped, mapped};
    return true;
  }
  return false;
}

}  // namespace plainroot::editor::prototype
