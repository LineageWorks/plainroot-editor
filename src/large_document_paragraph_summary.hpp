#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>

#include <unicode/uchar.h>
#include <unicode/uscript.h>

namespace plainroot::editor::prototype {

enum class ParagraphSummaryKind : std::uint8_t {
  unknown,
  simple_ltr_ascii,
  uniform_unicode,
  unsupported,
};

inline constexpr std::uint32_t kParagraphDirectionLtr = 1;
inline constexpr std::uint32_t kParagraphDirectionRtl = 2;
inline constexpr std::size_t kParagraphSummaryCodepointLimit = 64;
inline constexpr std::uint64_t kUnknownParagraphStrongOffset =
    std::numeric_limits<std::uint64_t>::max();

/* Source facts for renderer paths that can prove bounded layout safe. The
 * fixed codepoint set keeps index memory bounded even for very large files. */
struct ParagraphSummary final {
  ParagraphSummaryKind kind = ParagraphSummaryKind::unknown;
  /* First strong bidi direction in the full paragraph when no explicit bidi
   * controls are present. Kept for ordinary shaping when mixed text makes the
   * optimized uniform summary unsafe. */
  std::uint32_t base_direction = 0;
  std::uint64_t first_strong_byte_offset =
      kUnknownParagraphStrongOffset;
  /* Exact preceding strong character for bounded bidi context. This is valid
   * only for an unedited paragraph with no bidi controls. */
  std::uint32_t last_strong_codepoint = 0;
  std::uint64_t last_strong_byte_offset = 0;
  bool last_strong_context_known = false;
  std::uint32_t direction = 0;
  std::uint32_t script_tag = 0;
  std::uint32_t codepoint_count = 0;
  std::array<std::uint32_t, kParagraphSummaryCodepointLimit> codepoints{};
  std::array<std::uint64_t, 2> printable_ascii_characters{};

  bool contains_ascii(char value) const noexcept {
    const auto byte = static_cast<unsigned char>(value);
    if (kind != ParagraphSummaryKind::simple_ltr_ascii || byte < 0x20 ||
        byte > 0x7e)
      return false;
    const std::size_t bit = byte - 0x20;
    return (printable_ascii_characters[bit / 64] &
            (std::uint64_t{1} << (bit % 64))) != 0;
  }

  bool try_extend_with_utf8(std::string_view inserted,
                            bool at_paragraph_start) noexcept;
  bool try_retain_base_direction_after_edit(
      std::uint64_t edit_byte_offset, std::string_view inserted) noexcept;
};

class ParagraphSummaryBuilder final {
 public:
  void reset() noexcept {
    ascii_candidate_ = true;
    unicode_candidate_ = true;
    base_direction_supported_ = true;
    has_last_strong_ = false;
    last_strong_context_supported_ = true;
    bytes_seen_ = 0;
    base_direction_ = 0;
    first_strong_byte_offset_ = kUnknownParagraphStrongOffset;
    direction_ = 0;
    script_tag_ = 0;
    codepoint_count_ = 0;
    printable_ascii_characters_.fill(0);
  }

  void invalidate_after_edit(std::uint64_t byte_offset) noexcept {
    ascii_candidate_ = false;
    unicode_candidate_ = false;
    last_strong_context_supported_ = false;
    if (first_strong_byte_offset_ == kUnknownParagraphStrongOffset ||
        byte_offset <= first_strong_byte_offset_)
      base_direction_supported_ = false;
  }

  void append_codepoint(std::uint32_t codepoint,
                        std::uint8_t utf8_length) noexcept {
    if (utf8_length == 0 ||
        utf8_length > UINT64_MAX - bytes_seen_) {
      ascii_candidate_ = false;
      unicode_candidate_ = false;
      return;
    }
    if (utf8_length == 1 && codepoint <= 0x7f) {
      append_ascii_codepoint(codepoint);
      return;
    }
    if (bytes_seen_ == 0 && !is_latin_letter(codepoint))
      ascii_candidate_ = false;
    if (codepoint < 0x20 || codepoint > 0x7e)
      ascii_candidate_ = false;
    if (ascii_candidate_) {
      const std::size_t bit = codepoint - 0x20;
      printable_ascii_characters_[bit / 64] |=
          std::uint64_t{1} << (bit % 64);
    }
    bytes_seen_ += utf8_length;

    const UCharDirection bidi =
        u_charDirection(static_cast<UChar32>(codepoint));
    const bool bidi_control = u_hasBinaryProperty(
        static_cast<UChar32>(codepoint), UCHAR_BIDI_CONTROL);
    if (bidi_control) base_direction_supported_ = false;
    if (bidi == U_BLOCK_SEPARATOR || codepoint == 0x2028 ||
        codepoint == 0x2029)
      last_strong_context_supported_ = false;
    if (bidi_control || bidi == U_BLOCK_SEPARATOR ||
        codepoint < 0x20 || (codepoint >= 0x7f && codepoint <= 0x9f) ||
        codepoint == 0x2028 || codepoint == 0x2029) {
      unicode_candidate_ = false;
      return;
    }
    if (bidi == U_LEFT_TO_RIGHT || bidi == U_RIGHT_TO_LEFT ||
        bidi == U_RIGHT_TO_LEFT_ARABIC) {
      last_strong_codepoint_ = codepoint;
      last_strong_byte_offset_ = bytes_seen_ - utf8_length;
      has_last_strong_ = true;
    }
    std::uint32_t next_direction = 0;
    if (bidi == U_LEFT_TO_RIGHT)
      next_direction = kParagraphDirectionLtr;
    else if (bidi == U_RIGHT_TO_LEFT || bidi == U_RIGHT_TO_LEFT_ARABIC)
      next_direction = kParagraphDirectionRtl;
    if (next_direction != 0) {
      if (base_direction_ == 0) {
        base_direction_ = next_direction;
        first_strong_byte_offset_ = bytes_seen_ - utf8_length;
      }
      if (direction_ != 0 && direction_ != next_direction)
        unicode_candidate_ = false;
      direction_ = next_direction;
    }

    UErrorCode status = U_ZERO_ERROR;
    const UScriptCode script =
        uscript_getScript(static_cast<UChar32>(codepoint), &status);
    if (U_FAILURE(status)) {
      unicode_candidate_ = false;
    } else if (script != USCRIPT_COMMON && script != USCRIPT_INHERITED &&
               script != USCRIPT_UNKNOWN) {
      const char *short_name = uscript_getShortName(script);
      if (short_name == nullptr || std::strlen(short_name) != 4) {
        unicode_candidate_ = false;
      } else {
        const std::uint32_t next_script = pack_script_tag(short_name);
        if (script_tag_ != 0 && script_tag_ != next_script)
          unicode_candidate_ = false;
        script_tag_ = next_script;
      }
    }

    const auto begin = codepoints_.begin();
    const auto end = begin + static_cast<std::ptrdiff_t>(codepoint_count_);
    const auto position = std::lower_bound(begin, end, codepoint);
    if (position != end && *position == codepoint)
      return;
    if (codepoint_count_ == codepoints_.size()) {
      unicode_candidate_ = false;
      return;
    }
    std::move_backward(position, end, end + 1);
    *position = codepoint;
    ++codepoint_count_;
  }

  ParagraphSummary finish(std::uint64_t expected_bytes) const noexcept {
    ParagraphSummary summary;
    summary.first_strong_byte_offset =
        base_direction_supported_ ? first_strong_byte_offset_
                                  : kUnknownParagraphStrongOffset;
    summary.last_strong_context_known =
        last_strong_context_supported_ && base_direction_supported_ &&
        has_last_strong_;
    if (summary.last_strong_context_known) {
      summary.last_strong_codepoint = last_strong_codepoint_;
      summary.last_strong_byte_offset = last_strong_byte_offset_;
    }
    if (bytes_seen_ == 0 || bytes_seen_ != expected_bytes) {
      if (bytes_seen_ != expected_bytes)
        summary.last_strong_context_known = false;
      summary.kind = expected_bytes == 0 ? ParagraphSummaryKind::unknown
                                         : ParagraphSummaryKind::unsupported;
      summary.base_direction =
          base_direction_supported_ ? base_direction_ : 0;
      return summary;
    }
    summary.base_direction =
        base_direction_supported_ ? base_direction_ : 0;
    if (ascii_candidate_) {
      summary.kind = ParagraphSummaryKind::simple_ltr_ascii;
      summary.base_direction = kParagraphDirectionLtr;
      summary.printable_ascii_characters = printable_ascii_characters_;
    } else if (unicode_candidate_ && direction_ != 0 && script_tag_ != 0 &&
               codepoint_count_ != 0) {
      summary.kind = ParagraphSummaryKind::uniform_unicode;
      summary.direction = direction_;
      summary.script_tag = script_tag_;
      summary.codepoint_count = codepoint_count_;
      std::copy_n(codepoints_.begin(), codepoint_count_,
                  summary.codepoints.begin());
    } else {
      summary.kind = ParagraphSummaryKind::unsupported;
    }
    return summary;
  }

 private:
  void append_ascii_codepoint(std::uint32_t codepoint) noexcept {
    const std::uint64_t byte_offset = bytes_seen_;
    if (bytes_seen_ == 0 && !is_latin_letter(codepoint))
      ascii_candidate_ = false;
    if (codepoint < 0x20 || codepoint > 0x7e)
      ascii_candidate_ = false;
    if (ascii_candidate_) {
      const std::size_t bit = codepoint - 0x20;
      printable_ascii_characters_[bit / 64] |=
          std::uint64_t{1} << (bit % 64);
    }
    ++bytes_seen_;

    if (codepoint < 0x20 || codepoint == 0x7f) {
      unicode_candidate_ = false;
      return;
    }
    if (is_latin_letter(codepoint)) {
      last_strong_codepoint_ = codepoint;
      last_strong_byte_offset_ = byte_offset;
      has_last_strong_ = true;
      if (base_direction_ == 0) {
        base_direction_ = kParagraphDirectionLtr;
        first_strong_byte_offset_ = byte_offset;
      }
      if (direction_ != 0 && direction_ != kParagraphDirectionLtr)
        unicode_candidate_ = false;
      direction_ = kParagraphDirectionLtr;
      constexpr std::uint32_t kLatinScriptTag = 0x4c61746e;  // Latn
      if (script_tag_ != 0 && script_tag_ != kLatinScriptTag)
        unicode_candidate_ = false;
      script_tag_ = kLatinScriptTag;
    }

    const auto begin = codepoints_.begin();
    const auto end = begin + static_cast<std::ptrdiff_t>(codepoint_count_);
    const auto position = std::lower_bound(begin, end, codepoint);
    if (position != end && *position == codepoint) return;
    if (codepoint_count_ == codepoints_.size()) {
      unicode_candidate_ = false;
      return;
    }
    std::move_backward(position, end, end + 1);
    *position = codepoint;
    ++codepoint_count_;
  }

  static bool is_latin_letter(std::uint32_t value) noexcept {
    return (value >= 'A' && value <= 'Z') ||
           (value >= 'a' && value <= 'z');
  }

  static std::uint32_t pack_script_tag(const char *short_name) noexcept {
    std::uint32_t tag = 0;
    for (std::size_t index = 0; index < 4; ++index) {
      tag = (tag << 8) |
            static_cast<unsigned char>(short_name[index]);
    }
    return tag;
  }

  std::array<std::uint32_t, kParagraphSummaryCodepointLimit> codepoints_{};
  std::array<std::uint64_t, 2> printable_ascii_characters_{};
  std::uint32_t last_strong_codepoint_ = 0;
  std::uint64_t last_strong_byte_offset_ = 0;
  std::uint64_t bytes_seen_ = 0;
  std::uint64_t first_strong_byte_offset_ = UINT64_MAX;
  std::uint32_t codepoint_count_ = 0;
  std::uint32_t base_direction_ = 0;
  std::uint32_t direction_ = 0;
  std::uint32_t script_tag_ = 0;
  bool ascii_candidate_ = true;
  bool unicode_candidate_ = true;
  bool base_direction_supported_ = true;
  bool has_last_strong_ = false;
  bool last_strong_context_supported_ = true;
};

}  // namespace plainroot::editor::prototype
