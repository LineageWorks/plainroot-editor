#include "large_document_paragraph_summary.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string_view>

using namespace plainroot::editor::prototype;

namespace {

bool require(bool condition, const char* message) {
  if (condition)
    return true;
  std::cerr << "FAIL: " << message << '\n';
  return false;
}

void append(ParagraphSummaryBuilder* builder, std::uint32_t codepoint,
            std::uint8_t bytes) {
  builder->append_codepoint(codepoint, bytes);
}

}  // namespace

int main() {
  bool ok = true;
  ParagraphSummaryBuilder builder;

  constexpr std::string_view ascii = "Plainroot editor 256 MiB";
  for (const unsigned char byte : ascii)
    append(&builder, byte, 1);
  const auto ascii_summary = builder.finish(ascii.size());
  ok &= require(ascii_summary.kind ==
                    ParagraphSummaryKind::simple_ltr_ascii,
                "printable Latin ASCII summary remains supported");
  auto extended_ascii = ascii_summary;
  ok &= require(extended_ascii.try_extend_with_utf8("xy!", false) &&
                    extended_ascii.contains_ascii('x') &&
                    extended_ascii.contains_ascii('!'),
                "ASCII insertion extends the summary without scanning the row");
  auto unchanged_ascii = ascii_summary;
  ok &= require(!unchanged_ascii.try_extend_with_utf8("?", true) &&
                    unchanged_ascii.kind == ascii_summary.kind &&
                    !unchanged_ascii.contains_ascii('?'),
                "unsafe line-start insertion leaves ASCII metadata unchanged");
  ok &= require(unchanged_ascii.try_extend_with_utf8("Z", true) &&
                    unchanged_ascii.contains_ascii('Z'),
                "Latin letter insertion preserves the ASCII line-start rule");

  builder.reset();
  append(&builder, '!', 1);
  append(&builder, 'A', 1);
  const auto punctuation_leading_ascii = builder.finish(2);
  ok &= require(punctuation_leading_ascii.kind ==
                        ParagraphSummaryKind::uniform_unicode &&
                    punctuation_leading_ascii.base_direction == 1 &&
                    punctuation_leading_ascii.script_tag == 0x4c61746e,
                "ASCII fast path preserves direction and script after punctuation");

  builder.reset();
  append(&builder, 'A', 1);
  append(&builder, 0x7f, 1);
  const auto ascii_control = builder.finish(2);
  ok &= require(ascii_control.kind == ParagraphSummaryKind::unsupported &&
                    ascii_control.base_direction == 1,
                "ASCII controls remain unsupported while retaining base direction");

  builder.reset();
  append(&builder, 0x0645, 2);  // meem
  append(&builder, 0x0631, 2);  // reh
  append(&builder, 0x062d, 2);  // hah
  append(&builder, 0x0628, 2);  // beh
  append(&builder, 0x0627, 2);  // alef
  append(&builder, 0x20, 1);
  append(&builder, '1', 1);
  append(&builder, '2', 1);
  append(&builder, '3', 1);
  const auto arabic = builder.finish(14);
  ok &= require(arabic.kind == ParagraphSummaryKind::uniform_unicode,
                "Arabic with European digits has a uniform summary");
  ok &= require(arabic.direction == 2 && arabic.script_tag == 0x41726162,
                "Arabic summary records RTL direction and Arab script");
  ok &= require(arabic.last_strong_context_known &&
                    arabic.last_strong_codepoint == 0x0627 &&
                    arabic.last_strong_byte_offset == 8,
                "summary records the final strong codepoint and byte offset");
  ok &= require(arabic.codepoint_count == 9 &&
                     arabic.codepoints[0] == 0x20 &&
                     arabic.codepoints[4] == 0x0627 &&
                     arabic.codepoints[8] == 0x0645,
                "Unicode scalar set is exact, unique, and sorted");

  auto extended_arabic = arabic;
  constexpr std::string_view arabic_letter = "\xD9\x83";  // kaf
  ok &= require(extended_arabic.try_extend_with_utf8(arabic_letter, false) &&
                    extended_arabic.codepoint_count == 10 &&
                    !extended_arabic.last_strong_context_known &&
                    std::binary_search(extended_arabic.codepoints.begin(),
                                       extended_arabic.codepoints.begin() +
                                           extended_arabic.codepoint_count,
                                       0x0643),
                "same-script RTL insertion extends the bounded scalar set");
  auto unchanged_arabic = arabic;
  ok &= require(!unchanged_arabic.try_extend_with_utf8("A", false) &&
                    unchanged_arabic.codepoint_count == arabic.codepoint_count,
                "mixed-direction insertion cannot extend a Unicode summary");
  ok &= require(!unchanged_arabic.try_extend_with_utf8("\xD7\x90", false) &&
                    unchanged_arabic.codepoint_count == arabic.codepoint_count,
                "mixed-script insertion cannot extend a Unicode summary");
  ok &= require(!unchanged_arabic.try_extend_with_utf8("\xFF", false) &&
                    unchanged_arabic.codepoint_count == arabic.codepoint_count,
                "malformed UTF-8 cannot extend a Unicode summary");

  builder.reset();
  append(&builder, 0x0645, 2);
  append(&builder, 'A', 1);
  const auto mixed_directions = builder.finish(3);
  ok &= require(mixed_directions.kind == ParagraphSummaryKind::unsupported,
                "mixed strong directions fall back to ordinary shaping");
  ok &= require(mixed_directions.base_direction == 2,
                "mixed text keeps the first strong RTL base direction");
  ok &= require(mixed_directions.first_strong_byte_offset == 0,
                "summary records the byte offset of its first strong character");

  builder.reset();
  append(&builder, 'A', 1);
  append(&builder, 0x0645, 2);
  const auto mixed_directions_ltr_first = builder.finish(3);
  ok &= require(mixed_directions_ltr_first.kind ==
                    ParagraphSummaryKind::unsupported &&
                    mixed_directions_ltr_first.base_direction == 1 &&
                    mixed_directions_ltr_first.first_strong_byte_offset == 0,
                "mixed text keeps the first strong LTR base direction");
  auto retained_ltr = mixed_directions_ltr_first;
  ok &= require(retained_ltr.try_retain_base_direction_after_edit(1, "z") &&
                    retained_ltr.kind == ParagraphSummaryKind::unsupported &&
                    retained_ltr.base_direction == kParagraphDirectionLtr &&
                    retained_ltr.first_strong_byte_offset == 0 &&
                    !retained_ltr.last_strong_context_known,
                "edit after the first strong character retains only safe base direction");
  auto edited_first_strong = mixed_directions_ltr_first;
  ok &= require(!edited_first_strong.try_retain_base_direction_after_edit(
                    0, "\xd9\x85") &&
                    edited_first_strong.base_direction ==
                        kParagraphDirectionLtr,
                "edit at the first strong character does not retain stale direction");
  auto inserted_bidi_control = mixed_directions_ltr_first;
  ok &= require(!inserted_bidi_control.try_retain_base_direction_after_edit(
                    1, "\xe2\x80\xae"),
                "inserting an explicit bidi control invalidates retained direction");

  builder.reset();
  append(&builder, 0x0645, 2);
  append(&builder, 0x05d0, 2);
  const auto mixed_scripts = builder.finish(4);
  ok &= require(mixed_scripts.kind == ParagraphSummaryKind::unsupported,
                "mixed scripts fall back to ordinary shaping");
  ok &= require(mixed_scripts.base_direction == 2,
                "mixed scripts preserve their first strong direction");

  builder.reset();
  append(&builder, 0x2066, 3);  // LEFT-TO-RIGHT ISOLATE
  append(&builder, 0x05d0, 2);  // Isolated Hebrew must not seed the paragraph.
  append(&builder, 0x2069, 3);  // POP DIRECTIONAL ISOLATE
  append(&builder, 'A', 1);
  const auto isolated_text = builder.finish(9);
  ok &= require(isolated_text.kind == ParagraphSummaryKind::unsupported &&
                    isolated_text.base_direction == 0 &&
                    !isolated_text.last_strong_context_known,
                "explicit bidi controls disable the direction-only summary");

  builder.reset();
  append(&builder, 0x0645, 2);  // First strong character is RTL.
  append(&builder, 0x0631, 2);
  builder.invalidate_after_edit(32);
  const auto edited_after_first_strong = builder.finish(5);
  ok &= require(edited_after_first_strong.kind ==
                        ParagraphSummaryKind::unsupported &&
                    edited_after_first_strong.base_direction == 2 &&
                    !edited_after_first_strong.last_strong_context_known,
                "edit after first strong text preserves known RTL base direction");

  builder.reset();
  append(&builder, 0x0645, 2);
  append(&builder, 0x0631, 2);
  builder.invalidate_after_edit(0);
  const auto edited_at_first_strong = builder.finish(5);
  ok &= require(edited_at_first_strong.kind ==
                        ParagraphSummaryKind::unsupported &&
                    edited_at_first_strong.base_direction == 0,
                "edit at the first strong text clears unsafe base direction");

  builder.reset();
  for (std::uint32_t index = 0; index < 65; ++index)
    append(&builder, 0x0621 + index, 2);
  ok &= require(builder.finish(130).kind == ParagraphSummaryKind::unsupported,
                "codepoint summaries stop at their fixed memory bound");
  return ok ? 0 : 1;
}
