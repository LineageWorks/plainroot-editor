#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"

#include <algorithm>
#include <array>
#include <span>
#include <string_view>

namespace plainroot::editor::prototype {

SourceError LargeDocumentSource::read_line_window(
    std::uint64_t line_start, std::uint64_t line_length,
    bool line_length_known, std::uint64_t requested_offset,
    std::string *text, std::uint64_t *actual_offset,
    std::int32_t *native_error) {
  if (text == nullptr || actual_offset == nullptr || editable_ == nullptr)
    return SourceError::io_error;
  text->clear();
  *actual_offset = 0;
  if (!line_length_known && requested_offset != 0)
    return SourceError::out_of_range;
  if (line_length_known && requested_offset > line_length)
    return SourceError::out_of_range;

  std::uint64_t relative_offset = requested_offset;
  while (line_length_known && relative_offset > 0 &&
         relative_offset < line_length) {
    char byte = 0;
    std::size_t bytes_read = 0;
    const SourceError error = editable_->read(
        line_start + relative_offset, std::span<char>(&byte, 1), &bytes_read,
        native_error);
    if (error != SourceError::none)
      return error;
    if (bytes_read != 1)
      return SourceError::io_error;
    const auto value = static_cast<unsigned char>(byte);
    if ((value & 0xc0U) != 0x80U)
      break;
    --relative_offset;
  }

  constexpr std::size_t kWindowBytes = kMaximumLineBytes;
  constexpr std::size_t kReadAhead = 4;
  std::array<char, kWindowBytes + kReadAhead> buffer{};
  const std::uint64_t bytes_remaining =
      line_length_known ? line_length - relative_offset : kWindowBytes + kReadAhead;
  const std::size_t requested_bytes = static_cast<std::size_t>(
      std::min<std::uint64_t>(bytes_remaining, buffer.size()));
  std::size_t bytes_read = 0;
  const SourceError error = editable_->read(
      line_start + relative_offset,
      std::span<char>(buffer.data(), requested_bytes), &bytes_read,
      native_error);
  if (error != SourceError::none)
    return error;
  if (bytes_read < std::min<std::size_t>(requested_bytes, kWindowBytes) &&
      bytes_remaining > bytes_read)
    return SourceError::io_error;

  std::size_t window_bytes = std::min(bytes_read, kWindowBytes);
  if (window_bytes < bytes_read) {
    while (window_bytes > 0 &&
           (static_cast<unsigned char>(buffer[window_bytes]) & 0xc0U) ==
               0x80U)
      --window_bytes;
  }
  const std::string_view window(buffer.data(), window_bytes);
  if (!LargeDocumentPieceTable::valid_utf8(window) ||
      window.find_first_of("\r\n") != std::string_view::npos)
    return SourceError::invalid_text;

  try {
    text->assign(window);
  } catch (...) {
    return SourceError::out_of_memory;
  }
  *actual_offset = relative_offset;
  return SourceError::none;
}

}  // namespace plainroot::editor::prototype
