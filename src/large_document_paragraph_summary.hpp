#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace plainroot::editor::prototype {

enum class ParagraphSummaryKind : std::uint8_t {
  unknown,
  simple_ltr_ascii,
  unsupported,
};

/* Compact source facts for renderer paths that can prove a bounded local
 * layout safe. This first summary deliberately recognizes only printable
 * ASCII paragraphs with an initial Latin letter. */
struct ParagraphSummary final {
  ParagraphSummaryKind kind = ParagraphSummaryKind::unknown;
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
};

class ParagraphSummaryBuilder final {
 public:
  void reset() noexcept {
    candidate_ = true;
    bytes_seen_ = 0;
    printable_ascii_characters_.fill(0);
  }

  void append(std::uint8_t value) noexcept {
    if (bytes_seen_ == 0 && !is_latin_letter(value))
      candidate_ = false;
    if (value < 0x20 || value > 0x7e)
      candidate_ = false;
    if (candidate_) {
      const std::size_t bit = value - 0x20;
      printable_ascii_characters_[bit / 64] |=
          std::uint64_t{1} << (bit % 64);
    }
    if (bytes_seen_ != UINT64_MAX)
      ++bytes_seen_;
    else
      candidate_ = false;
  }

  ParagraphSummary finish(std::uint64_t expected_bytes) const noexcept {
    ParagraphSummary summary;
    if (!candidate_ || bytes_seen_ == 0 || bytes_seen_ != expected_bytes) {
      summary.kind = expected_bytes == 0 ? ParagraphSummaryKind::unknown
                                         : ParagraphSummaryKind::unsupported;
      return summary;
    }
    summary.kind = ParagraphSummaryKind::simple_ltr_ascii;
    summary.printable_ascii_characters = printable_ascii_characters_;
    return summary;
  }

 private:
  static bool is_latin_letter(std::uint8_t value) noexcept {
    return (value >= 'A' && value <= 'Z') ||
           (value >= 'a' && value <= 'z');
  }

  std::array<std::uint64_t, 2> printable_ascii_characters_{};
  std::uint64_t bytes_seen_ = 0;
  bool candidate_ = true;
};

}  // namespace plainroot::editor::prototype
