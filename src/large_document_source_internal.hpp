#pragma once

#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace plainroot::editor::prototype::detail {

inline constexpr std::size_t kScanChunkBytes = 64 * 1024;
inline constexpr std::uint64_t kSparseLineStride = 256;
inline constexpr std::uint64_t kSparseByteStride = 4 * 1024;
inline constexpr std::size_t kSparseIndexBudgetBytes = 16 * 1024 * 1024;
inline constexpr std::size_t kMaximumOutstandingRequests = 4;

inline SourceError map_stream_error(plainroot_core_stream_result_v1 result) {
  switch (result) {
  case PLAINROOT_CORE_STREAM_OK:
  case PLAINROOT_CORE_STREAM_END_OF_STREAM:
    return SourceError::none;
  case PLAINROOT_CORE_STREAM_OUT_OF_MEMORY:
    return SourceError::out_of_memory;
  case PLAINROOT_CORE_STREAM_INVALID_ARGUMENT:
  case PLAINROOT_CORE_STREAM_NOT_FOUND:
  case PLAINROOT_CORE_STREAM_PERMISSION_DENIED:
  case PLAINROOT_CORE_STREAM_NOT_DIRECTORY:
  case PLAINROOT_CORE_STREAM_NOT_SUPPORTED:
    return SourceError::open_failed;
  default:
    return SourceError::io_error;
  }
}

inline bool add_would_overflow(std::uint64_t left, std::uint64_t right) {
  return right > std::numeric_limits<std::uint64_t>::max() - left;
}

inline std::uint64_t scanned_current_line_bytes(
    std::uint64_t scan_offset, std::uint64_t line_start,
    bool pending_carriage_return, std::uint32_t utf8_minimum,
    std::uint8_t utf8_remaining) {
  if (scan_offset < line_start)
    return 0;
  std::uint64_t scanned = scan_offset - line_start;
  if (pending_carriage_return && scanned != 0)
    --scanned;
  if (utf8_remaining != 0) {
    // The UTF-8 validator retains the sequence width as its minimum scalar.
    // Exclude only the bytes of the unfinished sequence already read.
    const std::uint64_t width =
        utf8_minimum == 0x80 ? 2 : utf8_minimum == 0x800 ? 3 : 4;
    scanned -= std::min(scanned, width - utf8_remaining);
  }
  return scanned;
}

inline bool accept_utf8_byte(std::uint8_t value, std::uint32_t *codepoint,
                             std::uint32_t *minimum, std::uint8_t *remaining) {
  if (codepoint == nullptr || minimum == nullptr || remaining == nullptr)
    return false;
  if (*remaining == 0) {
    if (value <= 0x7f)
      return true;
    if (value >= 0xc2 && value <= 0xdf) {
      *codepoint = value & 0x1f;
      *minimum = 0x80;
      *remaining = 1;
      return true;
    }
    if (value >= 0xe0 && value <= 0xef) {
      *codepoint = value & 0x0f;
      *minimum = 0x800;
      *remaining = 2;
      return true;
    }
    if (value >= 0xf0 && value <= 0xf4) {
      *codepoint = value & 0x07;
      *minimum = 0x10000;
      *remaining = 3;
      return true;
    }
    return false;
  }

  if ((value & 0xc0) != 0x80)
    return false;
  *codepoint = (*codepoint << 6) | (value & 0x3f);
  --*remaining;
  if (*remaining != 0)
    return true;
  return *codepoint >= *minimum && *codepoint <= 0x10ffff &&
         !(*codepoint >= 0xd800 && *codepoint <= 0xdfff);
}

} // namespace plainroot::editor::prototype::detail
