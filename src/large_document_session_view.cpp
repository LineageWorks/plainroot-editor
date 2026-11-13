#include "large_document_session_prototype.hpp"
#include "large_document_grapheme.hpp"

#include <algorithm>
#include <limits>

namespace plainroot::editor::prototype {
namespace {

constexpr std::string_view kElision = "\xe2\x80\xa6";

bool add_document_offset(std::uint64_t base, std::size_t delta,
                         std::uint64_t *result) {
  if (result == nullptr || static_cast<std::uint64_t>(delta) >
          std::numeric_limits<std::uint64_t>::max() - base)
    return false;
  *result = base + static_cast<std::uint64_t>(delta);
  return true;
}

bool add_document_offset_u64(std::uint64_t base, std::uint64_t delta,
                             std::uint64_t *result) {
  if (result == nullptr || delta >
                               std::numeric_limits<std::uint64_t>::max() - base)
    return false;
  *result = base + delta;
  return true;
}

void enforce_editable_line_limit(ViewLine *line) noexcept {
  if (line == nullptr || line->oversized ||
      line->utf8.size() <= LargeDocumentSession::kMaximumEditableLineBytes)
    return;
  line->oversized = true;
  std::string{}.swap(line->utf8);
}

std::size_t display_bytes(const ViewLine &line) {
  return line.oversized ? kElision.size() : line.utf8.size();
}

bool build_text(std::vector<ViewLine> *lines, std::string *text) {
  if (lines == nullptr || text == nullptr) return false;
  std::size_t total = lines->empty() ? 0 : lines->size() - 1;
  for (const auto &line : *lines) {
    if (!line.oversized &&
        line.utf8.size() > LargeDocumentSession::kMaximumEditableLineBytes)
      return false;
    const std::size_t size = display_bytes(line);
    if (total > LargeDocumentSession::kMaximumViewportTextBytes ||
        size > LargeDocumentSession::kMaximumViewportTextBytes - total)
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
      result.append(line.utf8);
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

std::uint64_t LargeDocumentSession::line_for_view_offset(
    std::size_t view_offset) const {
  if (lines_.empty()) return 0;
  view_offset = std::min(view_offset, viewport_text_.size());
  std::size_t line_view_start = 0;
  for (const auto &line : lines_) {
    const std::size_t line_view_end = line_view_start + display_bytes(line);
    if (view_offset <= line_view_end) return line.line_number;
    line_view_start = line_view_end + 1;
  }
  return lines_.back().line_number;
}

bool LargeDocumentSession::paragraph_is_rtl_at(std::size_t view_offset,
                                                bool fallback) const {
  if (lines_.empty()) return fallback;
  const std::uint64_t line_number = line_for_view_offset(view_offset);
  for (const ViewLine &line : lines_) {
    if (line.line_number != line_number) continue;
    if (line.paragraph_summary.base_direction == kParagraphDirectionLtr)
      return false;
    if (line.paragraph_summary.base_direction == kParagraphDirectionRtl)
      return true;
    return fallback;
  }
  return fallback;
}

bool LargeDocumentSession::map_view_offset(
    std::size_t view_offset, std::uint64_t *document_offset) const {
  if (document_offset == nullptr || lines_.empty()) return false;
  view_offset = std::min(view_offset, viewport_text_.size());
  std::size_t line_view_start = 0;
  for (std::size_t index = 0; index < lines_.size(); ++index) {
    const auto &line = lines_[index];
    const std::size_t line_view_end = line_view_start + display_bytes(line);

    if (line.oversized) {
      if (view_offset == line_view_start) {
        *document_offset = line.document_byte_offset;
        return true;
      }
      if (view_offset == line_view_end) {
        return add_document_offset(line.document_byte_offset, line.byte_length,
                                  document_offset);
      }
    } else if (view_offset >= line_view_start &&
               view_offset <= line_view_end) {
      std::uint64_t line_window_start = line.document_byte_offset;
      if (line.windowed &&
          !add_document_offset_u64(line_window_start, line.window_offset,
                                   &line_window_start))
        return false;
      return add_document_offset(line_window_start,
                                 view_offset - line_view_start,
                                 document_offset);
    }
    if (index + 1 < lines_.size()) {
      line_view_start = line_view_end + 1;
    }
  }

  const auto &last = lines_.back();
  if (last.oversized) {
    return add_document_offset(last.document_byte_offset, last.byte_length,
                               document_offset);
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
    if (line.oversized) {
      std::uint64_t line_end = 0;
      if (document_offset == line.document_byte_offset) {
        *view_offset = line_view_start;
        return true;
      }
      if (add_document_offset(line.document_byte_offset, line.byte_length,
                              &line_end) &&
          document_offset == line_end) {
        *view_offset = line_view_start + display_bytes(line);
        return true;
      }
    } else {
      std::uint64_t window_start = line.document_byte_offset;
      std::uint64_t line_end = 0;
      if ((!line.windowed ||
           add_document_offset_u64(window_start, line.window_offset,
                                   &window_start)) &&
          add_document_offset(window_start, line.utf8.size(), &line_end) &&
          document_offset >= window_start &&
          document_offset <= line_end) {
        *view_offset = line_view_start + static_cast<std::size_t>(
            document_offset - window_start);
        return true;
      }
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

bool LargeDocumentSession::update_viewport(ViewCompletion &completion,
                                           bool append) {
  if (completion.error != SourceError::none || completion.lines.empty())
    return false;
  try {
    std::vector<ViewLine> next_lines;
    if (append) {
      next_lines = lines_;
    }
    for (auto &line : completion.lines) {
      enforce_editable_line_limit(&line);
      next_lines.push_back(std::move(line));
    }

    std::string next_text;
    if (!build_text(&next_lines, &next_text)) return false;
    lines_.swap(next_lines);
    viewport_text_.swap(next_text);
    if (!append) {
      line_window_line_ = 0;
      line_window_offset_ = 0;
    }
    for (const ViewLine &line : lines_) {
      if (line.windowed) {
        line_window_line_ = line.line_number;
        line_window_offset_ = line.window_offset;
        break;
      }
    }
    if (pending_line_window_seek_) {
      const auto target = std::find_if(
          lines_.begin(), lines_.end(), [this](const ViewLine &line) {
            return line.line_number == line_window_line_ && line.windowed;
          });
      if (target == lines_.end() ||
          pending_document_cursor_ < target->document_byte_offset)
        return false;
      const std::uint64_t line_relative =
          pending_document_cursor_ - target->document_byte_offset;
      if (line_relative < target->window_offset ||
          line_relative - target->window_offset > target->utf8.size())
        return false;
      std::size_t local_offset = static_cast<std::size_t>(
          line_relative - target->window_offset);
      if (!detail::nearest_grapheme_boundary(target->utf8, local_offset,
                                             &local_offset))
        return false;
      std::uint64_t selected_offset = target->document_byte_offset;
      if (!add_document_offset_u64(selected_offset, target->window_offset,
                                   &selected_offset) ||
          !add_document_offset(selected_offset, local_offset,
                               &selected_offset))
        return false;
      pending_document_anchor_ = selected_offset;
      pending_document_cursor_ = selected_offset;
      pending_document_anchor_line_ = target->line_number;
      pending_document_cursor_line_ = target->line_number;
      pending_line_window_seek_ = false;
    }
    if (pending_document_selection_valid_ && !pending_find_view_) {
      const auto map_or_clamp = [this](std::uint64_t document_offset) {
        std::size_t view_offset = 0;
        if (map_document_offset(document_offset, &view_offset))
          return view_offset;
        std::size_t window_line_view_start = 0;
        for (std::size_t index = 0; index < lines_.size(); ++index) {
          const ViewLine &line = lines_[index];
          const std::size_t line_view_end =
              window_line_view_start + display_bytes(line);
          if (line.windowed) {
            std::uint64_t physical_end = 0;
            std::uint64_t window_start = line.document_byte_offset;
            std::uint64_t window_end = 0;
            if (add_document_offset_u64(line.document_byte_offset,
                                        line.byte_length, &physical_end) &&
                add_document_offset_u64(window_start, line.window_offset,
                                        &window_start) &&
                add_document_offset(window_start, line.utf8.size(),
                                    &window_end) &&
                document_offset >= line.document_byte_offset &&
                document_offset <= physical_end) {
              if (document_offset < window_start)
                return window_line_view_start;
              if (document_offset > window_end) return line_view_end;
            }
          }
          window_line_view_start = line_view_end +
              (index + 1 < lines_.size() ? 1 : 0);
        }

        std::size_t line_view_start = 0;
        std::uint64_t nearest_distance =
            std::numeric_limits<std::uint64_t>::max();
        std::size_t nearest_view_offset = 0;
        for (std::size_t index = 0; index < lines_.size(); ++index) {
          const ViewLine &line = lines_[index];
          std::uint64_t visible_start = line.document_byte_offset;
          std::uint64_t visible_end = line.document_byte_offset;
          if (line.oversized) {
            if (!add_document_offset_u64(visible_end, line.byte_length,
                                         &visible_end))
              continue;
          } else {
            if (line.windowed &&
                !add_document_offset_u64(visible_start, line.window_offset,
                                         &visible_start))
              continue;
            if (!add_document_offset(visible_start, line.utf8.size(),
                                     &visible_end))
              continue;
          }
          const std::size_t line_view_end =
              line_view_start + display_bytes(line);
          const auto consider = [&](std::uint64_t candidate,
                                    std::size_t candidate_view) {
            const std::uint64_t distance = document_offset >= candidate
                ? document_offset - candidate : candidate - document_offset;
            if (distance < nearest_distance) {
              nearest_distance = distance;
              nearest_view_offset = candidate_view;
            }
          };
          consider(visible_start, line_view_start);
          consider(visible_end, line_view_end);
          line_view_start = line_view_end +
              (index + 1 < lines_.size() ? 1 : 0);
        }
        return nearest_view_offset;
      };
      selection_.anchor = map_or_clamp(pending_document_anchor_);
      selection_.cursor = map_or_clamp(pending_document_cursor_);
      selection_anchor_affinity_ = pending_document_anchor_affinity_;
      selection_cursor_affinity_ = pending_document_cursor_affinity_;
      if (pending_selection_target_valid_) {
        const auto target = std::find_if(
            lines_.begin(), lines_.end(), [this](const ViewLine &line) {
              return line.line_number == pending_selection_target_line_;
            });
        if (target == lines_.end()) {
          pending_selection_target_valid_ = false;
          pending_document_selection_valid_ = false;
          return false;
        }

        std::uint64_t target_offset = target->document_byte_offset;
        if (target->oversized) {
          const std::uint64_t edge =
              pending_selection_target_column_ > target->byte_length / 2
                  ? target->byte_length
                  : 0;
          if (!add_document_offset_u64(target_offset, edge, &target_offset)) {
            pending_selection_target_valid_ = false;
            pending_document_selection_valid_ = false;
            return false;
          }
        } else {
          std::size_t column = static_cast<std::size_t>(
              std::min<std::uint64_t>(pending_selection_target_column_,
                                      target->utf8.size()));
          if (!detail::nearest_grapheme_boundary(target->utf8, column,
                                                 &column)) {
            pending_selection_target_valid_ = false;
            pending_document_selection_valid_ = false;
            return false;
          }
          if (target->windowed &&
              !add_document_offset_u64(target_offset, target->window_offset,
                                       &target_offset)) {
            pending_selection_target_valid_ = false;
            pending_document_selection_valid_ = false;
            return false;
          }
          if (!add_document_offset(target_offset, column, &target_offset)) {
            pending_selection_target_valid_ = false;
            pending_document_selection_valid_ = false;
            return false;
          }
        }
        if (!map_document_offset(target_offset, &selection_.cursor)) {
          pending_selection_target_valid_ = false;
          pending_document_selection_valid_ = false;
          return false;
        }
        pending_document_cursor_ = target_offset;
        pending_document_cursor_line_ = target->line_number;
      }
      if (pending_window_selection_step_ != 0) {
        std::size_t line_view_start = 0;
        const ViewLine *selection_line = nullptr;
        for (const ViewLine &line : lines_) {
          const std::size_t line_view_end =
              line_view_start + display_bytes(line);
          if (line.line_number == pending_document_cursor_line_ &&
              selection_.cursor >= line_view_start &&
              selection_.cursor <= line_view_end) {
            selection_line = &line;
            break;
          }
          line_view_start = line_view_end + 1;
        }
        if (selection_line == nullptr || !selection_line->windowed ||
            selection_.cursor - line_view_start > selection_line->utf8.size())
          return false;
        std::size_t line_cursor = 0;
        const std::size_t line_offset = selection_.cursor - line_view_start;
        if (!detail::adjacent_grapheme_boundary(
                selection_line->utf8, line_offset,
                pending_window_selection_step_, &line_cursor))
          return false;
        const std::size_t stepped_cursor = line_view_start + line_cursor;
        std::uint64_t document_cursor = 0;
        if (stepped_cursor != selection_.cursor &&
            map_view_offset(stepped_cursor, &document_cursor)) {
          selection_.cursor = stepped_cursor;
          pending_document_cursor_ = document_cursor;
        }
        pending_window_selection_step_ = 0;
      }
      document_selection_ = {pending_document_anchor_,
                             pending_document_cursor_};
      document_selection_valid_ = true;
      document_selection_anchor_affinity_ =
          pending_document_anchor_affinity_;
      document_selection_cursor_affinity_ =
          pending_document_cursor_affinity_;
      document_selection_anchor_line_ = pending_document_anchor_line_;
      document_selection_cursor_line_ = pending_document_cursor_line_;
      pending_document_selection_valid_ = false;
      pending_selection_target_valid_ = false;
    } else if (!pending_find_view_) {
      selection_.anchor = std::min(selection_.anchor, viewport_text_.size());
      selection_.cursor = std::min(selection_.cursor, viewport_text_.size());
    }
    return true;
  } catch (...) {
    return false;
  }
}

}  // namespace plainroot::editor::prototype
