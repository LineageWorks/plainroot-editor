#include "large_document_paragraph_summary.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>

#include <unicode/utf8.h>

namespace plainroot::editor::prototype {
namespace {

bool is_latin_letter(std::uint32_t value) noexcept {
  return (value >= 'A' && value <= 'Z') ||
         (value >= 'a' && value <= 'z');
}

bool is_forbidden_unicode(UChar32 codepoint) noexcept {
  const auto value = static_cast<std::uint32_t>(codepoint);
  return u_hasBinaryProperty(codepoint, UCHAR_BIDI_CONTROL) || value < 0x20 ||
         (value >= 0x7f && value <= 0x9f) || value == 0x2028 ||
         value == 0x2029;
}

std::uint32_t pack_script_tag(const char *short_name) noexcept {
  std::uint32_t tag = 0;
  for (std::size_t index = 0; index < 4; ++index)
    tag = (tag << 8) | static_cast<unsigned char>(short_name[index]);
  return tag;
}

}  // namespace

bool ParagraphSummary::try_extend_with_utf8(
    std::string_view inserted, bool at_paragraph_start) noexcept {
  if (inserted.empty()) return true;
  ParagraphSummary extended = *this;
  // The summary does not retain the insertion byte offset, so it cannot
  // safely keep the final-strong position after an edit.
  extended.last_strong_context_known = false;
  if (kind == ParagraphSummaryKind::simple_ltr_ascii) {
    for (std::size_t index = 0; index < inserted.size(); ++index) {
      const auto byte = static_cast<unsigned char>(inserted[index]);
      if (byte < 0x20 || byte > 0x7e ||
          (index == 0 && at_paragraph_start && !is_latin_letter(byte)))
        return false;
      const std::size_t bit = byte - 0x20;
      extended.printable_ascii_characters[bit / 64] |=
          std::uint64_t{1} << (bit % 64);
    }
    if (at_paragraph_start)
      extended.first_strong_byte_offset = 0;
    *this = extended;
    return true;
  }
  if (kind != ParagraphSummaryKind::uniform_unicode ||
      codepoint_count > codepoints.size() || codepoint_count == 0 ||
      (direction != 1 && direction != 2) || script_tag == 0 ||
      first_strong_byte_offset == kUnknownParagraphStrongOffset ||
      inserted.size() > static_cast<std::size_t>(
                            std::numeric_limits<std::int32_t>::max()))
    return false;

  const auto *bytes = reinterpret_cast<const std::uint8_t *>(inserted.data());
  const std::int32_t length = static_cast<std::int32_t>(inserted.size());
  std::int32_t cursor = 0;
  std::uint64_t inserted_first_strong_offset =
      kUnknownParagraphStrongOffset;
  while (cursor < length) {
    const std::int32_t codepoint_start = cursor;
    UChar32 codepoint = 0;
    U8_NEXT(bytes, cursor, length, codepoint);
    if (codepoint < 0 || is_forbidden_unicode(codepoint)) return false;

    const UCharDirection bidi = u_charDirection(codepoint);
    if (inserted_first_strong_offset == kUnknownParagraphStrongOffset &&
        (bidi == U_LEFT_TO_RIGHT || bidi == U_RIGHT_TO_LEFT ||
         bidi == U_RIGHT_TO_LEFT_ARABIC))
      inserted_first_strong_offset =
          static_cast<std::uint64_t>(codepoint_start);
    if ((bidi == U_LEFT_TO_RIGHT && direction != 1) ||
        ((bidi == U_RIGHT_TO_LEFT || bidi == U_RIGHT_TO_LEFT_ARABIC) &&
         direction != 2))
      return false;

    UErrorCode status = U_ZERO_ERROR;
    const UScriptCode script = uscript_getScript(codepoint, &status);
    if (U_FAILURE(status)) return false;
    if (script != USCRIPT_COMMON && script != USCRIPT_INHERITED &&
        script != USCRIPT_UNKNOWN) {
      const char *short_name = uscript_getShortName(script);
      if (short_name == nullptr || std::strlen(short_name) != 4 ||
          pack_script_tag(short_name) != script_tag)
        return false;
    }

    const auto end = extended.codepoints.begin() +
                     static_cast<std::ptrdiff_t>(extended.codepoint_count);
    const auto position =
        std::lower_bound(extended.codepoints.begin(), end,
                         static_cast<std::uint32_t>(codepoint));
    if (position != end && *position == static_cast<std::uint32_t>(codepoint))
      continue;
    if (extended.codepoint_count == extended.codepoints.size()) return false;
    std::move_backward(position, end, end + 1);
    *position = static_cast<std::uint32_t>(codepoint);
    ++extended.codepoint_count;
  }
  if (at_paragraph_start) {
    if (inserted_first_strong_offset != kUnknownParagraphStrongOffset) {
      extended.first_strong_byte_offset = inserted_first_strong_offset;
    } else if (inserted.size() <=
               std::numeric_limits<std::uint64_t>::max() -
                   extended.first_strong_byte_offset) {
      extended.first_strong_byte_offset += inserted.size();
    } else {
      return false;
    }
  }
  *this = extended;
  return true;
}

bool ParagraphSummary::try_retain_base_direction_after_edit(
    std::uint64_t edit_byte_offset, std::string_view inserted) noexcept {
  if (base_direction == 0 ||
      first_strong_byte_offset == kUnknownParagraphStrongOffset ||
      edit_byte_offset <= first_strong_byte_offset ||
      inserted.size() > static_cast<std::size_t>(
                            std::numeric_limits<std::int32_t>::max()))
    return false;

  const auto *bytes = reinterpret_cast<const std::uint8_t *>(inserted.data());
  const std::int32_t length = static_cast<std::int32_t>(inserted.size());
  std::int32_t cursor = 0;
  while (cursor < length) {
    UChar32 codepoint = 0;
    U8_NEXT(bytes, cursor, length, codepoint);
    if (codepoint < 0 || is_forbidden_unicode(codepoint) ||
        u_charDirection(codepoint) == U_BLOCK_SEPARATOR)
      return false;
  }

  ParagraphSummary retained = *this;
  retained.kind = ParagraphSummaryKind::unsupported;
  retained.last_strong_codepoint = 0;
  retained.last_strong_byte_offset = 0;
  retained.last_strong_context_known = false;
  retained.direction = 0;
  retained.script_tag = 0;
  retained.codepoint_count = 0;
  retained.codepoints.fill(0);
  retained.printable_ascii_characters.fill(0);
  *this = retained;
  return true;
}

}  // namespace plainroot::editor::prototype
