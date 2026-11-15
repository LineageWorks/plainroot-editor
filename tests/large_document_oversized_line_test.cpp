#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "large_document_piece_table_prototype.hpp"
#include "large_document_source_prototype.hpp"

namespace {
using namespace std::chrono_literals;
using plainroot::editor::prototype::EditResult;
using plainroot::editor::prototype::LargeDocumentPieceTable;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::ParagraphSummaryKind;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;

int failures = 0;

bool check(bool condition, std::string_view message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
  return condition;
}

bool await_request(LargeDocumentSource& source, std::uint64_t request_id,
                   ViewCompletion* result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    source.wait_for_completion(100ms);
    ViewCompletion completion;
    while (source.take_completion(&completion)) {
      if (completion.request_id == request_id) {
        *result = std::move(completion);
        return true;
      }
    }
  }
  return false;
}

bool read_lines(LargeDocumentSource& source, std::uint64_t revision,
                ViewCompletion* completion) {
  std::uint64_t request_id = 0;
  if (source.request_lines(1, 4, revision, &request_id) !=
      RequestStatus::queued)
    return false;
  return await_request(source, request_id, completion);
}

bool read_line_window(LargeDocumentSource& source, std::uint64_t revision,
                      std::uint64_t window_offset,
                      ViewCompletion* completion) {
  std::uint64_t request_id = 0;
  if (source.request_line_window(1, 4, 2, window_offset, revision,
                                 &request_id) != RequestStatus::queued)
    return false;
  return await_request(source, request_id, completion);
}

bool replace(LargeDocumentSource& source, std::uint64_t offset,
             std::uint64_t removed, std::string_view inserted,
             std::uint64_t revision, ViewCompletion* completion) {
  std::uint64_t request_id = 0;
  if (source.request_replace(offset, removed, inserted, revision,
                             &request_id) != RequestStatus::queued)
    return false;
  return await_request(source, request_id, completion);
}

bool check_oversized_view(const ViewCompletion& completion,
                          std::uint64_t revision, std::uint64_t long_line_bytes,
                          std::uint64_t long_line_offset,
                          std::uint64_t following_line_offset,
                          std::uint64_t final_line_offset,
                          std::string_view first_line,
                          std::string_view following_line) {
  bool ok = true;
  ok &= check(completion.error == SourceError::none,
              "viewport succeeds for an oversized line");
  ok &= check(completion.document_revision == revision,
              "viewport returns the current document revision");
  ok &= check(completion.line_count_exact && completion.index_complete &&
                  completion.range_complete && completion.lines.size() == 4,
              "viewport has four complete indexed lines");
  if (completion.lines.size() != 4) return false;

  ok &= check(completion.lines[0].line_number == 1 &&
                  completion.lines[0].document_byte_offset == 0 &&
                  completion.lines[0].utf8 == first_line &&
                  completion.lines[0].byte_length == first_line.size() &&
                  !completion.lines[0].oversized,
              "ordinary line before the oversized row remains materialized");
  ok &= check(
      completion.lines[1].line_number == 2 &&
          completion.lines[1].document_byte_offset == long_line_offset &&
          completion.lines[1].byte_length == long_line_bytes &&
          completion.lines[1].oversized && completion.lines[1].utf8.empty(),
      "oversized row returns exact metadata without retaining text");
  ok &= check(
      completion.lines[2].line_number == 3 &&
          completion.lines[2].document_byte_offset == following_line_offset &&
          completion.lines[2].utf8 == following_line &&
          completion.lines[2].byte_length == following_line.size() &&
          !completion.lines[2].oversized,
      "ordinary line after the oversized row remains materialized");
  ok &=
      check(completion.lines[3].line_number == 4 &&
                completion.lines[3].document_byte_offset == final_line_offset &&
                completion.lines[3].utf8 == "last" &&
                completion.lines[3].byte_length == 4 &&
                !completion.lines[3].oversized,
            "line after the oversized row has the correct shifted offset");
  return ok;
}

bool run_source_contract(const std::filesystem::path& fixture,
                         const std::string& document,
                         std::uint64_t long_line_bytes) {
  {
    std::ofstream output(fixture, std::ios::binary | std::ios::trunc);
    if (!output || !output.write(document.data(),
                                 static_cast<std::streamsize>(document.size())))
      return check(false, "write oversized-line fixture");
  }

  LargeDocumentSource source(fixture.string());
  if (!check(source.start(), "start source worker")) return false;
  if (!check(source.wait_for_index(10s), "index oversized-line fixture"))
    return false;
  const auto progress = source.progress();
  if (!check(!progress.failed && progress.index_complete &&
                 progress.line_count_exact && progress.known_line_starts == 4,
             "initial index reports four exact lines"))
    return false;

  ViewCompletion completion;
  if (!check(read_lines(source, 1, &completion), "read original viewport"))
    return false;
  if (!check_oversized_view(completion, 1, long_line_bytes, 7,
                            long_line_bytes + 8, long_line_bytes + 14, "before",
                            "after"))
    return false;

  if (!check(read_line_window(source, 1, LargeDocumentSource::kMaximumLineBytes,
                              &completion),
             "read a bounded window from the oversized row"))
    return false;
  if (!check(completion.error == SourceError::none &&
                 completion.lines.size() == 4 &&
                 completion.lines[1].windowed &&
                 !completion.lines[1].oversized &&
                 completion.lines[1].window_offset <=
                     LargeDocumentSource::kMaximumLineBytes &&
                 completion.lines[1].byte_length == long_line_bytes &&
                 completion.lines[1].utf8 ==
                     std::string_view(document).substr(
                         7 + completion.lines[1].window_offset,
                         completion.lines[1].utf8.size()),
             "long-line window is bounded, valid, and source-mapped"))
    return false;

  const std::uint64_t window_offset = completion.lines[1].window_offset;
  if (!check(completion.lines[1].paragraph_summary.kind ==
                     ParagraphSummaryKind::unsupported &&
                 completion.lines[1].paragraph_summary.base_direction == 1 &&
                 completion.lines[1].paragraph_summary.first_strong_byte_offset ==
                     0,
             "mixed oversized row records its LTR first-strong position"))
    return false;
  const std::uint64_t long_line_insert = 7 + window_offset + 4;
  if (!check(replace(source, long_line_insert, 0, "x", 1, &completion),
             "request a bounded flat-text edit inside the oversized row") ||
      !check(completion.edit.result == EditResult::applied &&
                 completion.edit.document_revision == 2 &&
                 completion.edit.undoable,
             "flat-text edit updates the oversized row without rejecting it"))
    return false;
  if (!check(source.progress().index_complete &&
                 source.progress().last_edit_reindex_bytes == 0,
             "oversized-row edit repairs its index without rescanning the row"))
    return false;
  if (!check(read_line_window(source, 2, window_offset, &completion) &&
                 completion.error == SourceError::none &&
                 completion.lines.size() == 4 &&
                 completion.lines[1].paragraph_summary.kind ==
                     ParagraphSummaryKind::unsupported &&
                 completion.lines[1].paragraph_summary.base_direction == 1 &&
                 completion.lines[1].paragraph_summary.first_strong_byte_offset ==
                     0,
             "edit after the first strong character keeps the safe base direction"))
    return false;

  if (!check(replace(source, 0, 6, "prior", 2, &completion),
             "replace a line before the oversized row"))
    return false;
  if (!check(completion.edit.result == EditResult::applied &&
                 completion.edit.document_revision == 3 &&
                 completion.edit.line_count_exact &&
                 completion.edit.line_count == 4,
             "edit before the oversized row preserves the exact line count"))
    return false;

  const std::uint64_t following_line_offset = long_line_bytes + 8;
  if (!check(
          replace(source, following_line_offset, 5, "after!!", 3, &completion),
          "replace a line after the oversized row"))
    return false;
  if (!check(completion.edit.result == EditResult::applied &&
                 completion.edit.document_revision == 4 &&
                 completion.edit.document_bytes == document.size() + 2,
             "edit after the oversized row advances revision and size"))
    return false;
  if (!check(source.wait_for_index(10s),
             "rebuild the sparse index after adjacent edits"))
    return false;
  if (!check(read_lines(source, 4, &completion),
             "read viewport after adjacent edits"))
    return false;
  const bool view_ok = check_oversized_view(
      completion, 4, long_line_bytes + 1, 6, long_line_bytes + 8,
      long_line_bytes + 16, "prior", "after!!");
  source.stop();
  return view_ok;
}

bool check_unicode_paragraph_summary(const std::filesystem::path& fixture) {
  std::string document;
  constexpr std::string_view phrase =
      "\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 123 ";
  for (std::size_t index = 0; index < 500; ++index)
    document.append(phrase);
  document.append("\nnext");
  {
    std::ofstream output(fixture, std::ios::binary | std::ios::trunc);
    if (!output ||
        !output.write(document.data(),
                      static_cast<std::streamsize>(document.size())))
      return check(false, "write Unicode paragraph summary fixture");
  }

  LargeDocumentSource source(fixture.string());
  if (!check(source.start(), "start Unicode summary source") ||
      !check(source.wait_for_index(10s) && source.progress().index_complete,
             "index oversized Arabic paragraph"))
    return false;

  const auto request_window = [&](std::uint64_t revision,
                                  ViewCompletion* completion) {
    std::uint64_t request_id = 0;
    return source.request_line_window(
               1, 1, 1, 1024, revision,
               &request_id) == RequestStatus::queued &&
           await_request(source, request_id, completion);
  };
  ViewCompletion completion;
  if (!check(request_window(1, &completion),
             "read bounded Arabic paragraph window"))
    return false;
  if (!check(completion.error == SourceError::none &&
                 completion.lines.size() == 1 &&
                 completion.lines[0].windowed &&
                 completion.lines[0].paragraph_summary.kind ==
                     ParagraphSummaryKind::uniform_unicode &&
                 completion.lines[0].paragraph_summary.direction == 2 &&
                 completion.lines[0].paragraph_summary.script_tag ==
                     0x41726162U,
             "index retains RTL Arabic script facts for the visible slice"))
    return false;
  const auto& arabic_window = completion.lines[0];
  const std::string_view shaping_context(arabic_window.shaping_context_utf8);
  const bool context_matches_item =
      arabic_window.shaping_context_item_offset <= shaping_context.size() &&
      arabic_window.utf8.size() <=
          shaping_context.size() - arabic_window.shaping_context_item_offset &&
      shaping_context.substr(arabic_window.shaping_context_item_offset,
                             arabic_window.utf8.size()) == arabic_window.utf8;
  if (!check(context_matches_item &&
                 arabic_window.shaping_context_item_offset > 0 &&
                 arabic_window.shaping_context_item_offset +
                         arabic_window.utf8.size() <
                     shaping_context.size() &&
                 shaping_context.size() <= 160 * 1024,
             "Arabic window carries bounded matching prefix and suffix context"))
    return false;

  std::uint64_t edit_request = 0;
  if (!check(source.request_replace(0, 0, "!", 1, &edit_request) ==
                 RequestStatus::queued &&
                 await_request(source, edit_request, &completion),
             "insert common punctuation into the Arabic paragraph"))
    return false;
  if (!check(completion.edit.result == EditResult::applied,
             "Unicode paragraph edit is applied"))
    return false;
  if (!check(source.wait_for_index(10s) && source.progress().index_complete,
             "Unicode paragraph reindex completes after edit"))
    return false;
  if (!check(request_window(2, &completion),
             "read Unicode paragraph window after edit"))
    return false;
  if (!check(completion.lines.size() == 1 &&
                 completion.lines[0].paragraph_summary.kind ==
                     ParagraphSummaryKind::uniform_unicode &&
                 completion.lines[0].paragraph_summary.direction == 2 &&
                 completion.lines[0].paragraph_summary.script_tag ==
                     0x41726162U &&
                 std::binary_search(
                     completion.lines[0].paragraph_summary.codepoints.begin(),
                     completion.lines[0].paragraph_summary.codepoints.begin() +
                         completion.lines[0]
                             .paragraph_summary.codepoint_count,
                     0x21),
             "safe punctuation insertion extends the Unicode summary"))
    return false;
  source.stop();
  return true;
}

bool check_dense_emoji_window(const std::filesystem::path& fixture) {
  constexpr std::string_view emoji = "\xf0\x9f\x8c\x8d";
  constexpr std::size_t kEmojiCount = 100'000;
  std::string line;
  line.reserve(emoji.size() * kEmojiCount);
  for (std::size_t index = 0; index < kEmojiCount; ++index)
    line.append(emoji);

  {
    std::ofstream output(fixture, std::ios::binary | std::ios::trunc);
    if (!output ||
        !output.write(line.data(), static_cast<std::streamsize>(line.size())))
      return check(false, "write the dense emoji line fixture");
  }

  LargeDocumentSource source(fixture.string());
  if (!check(source.start(), "start the dense emoji source") ||
      !check(source.wait_for_index(10s) && source.progress().index_complete,
             "index the dense emoji line"))
    return false;

  constexpr std::uint64_t kRequestedOffset = 180'000;
  std::uint64_t request_id = 0;
  ViewCompletion completion;
  if (!check(source.request_line_window(1, 1, 1, kRequestedOffset, 1,
                                       &request_id) == RequestStatus::queued &&
                 await_request(source, request_id, &completion),
             "request a window in the middle of the dense emoji line"))
    return false;

  if (!check(completion.error == SourceError::none &&
                 completion.lines.size() == 1 &&
                 completion.lines[0].windowed &&
                 !completion.lines[0].shaping_context_is_complete_paragraph,
             "dense emoji line returns a bounded partial window"))
    return false;

  const auto& window = completion.lines[0];
  const std::string_view context(window.shaping_context_utf8);
  const bool item_matches_context =
      window.shaping_context_item_offset <= context.size() &&
      window.utf8.size() <= context.size() - window.shaping_context_item_offset &&
      context.substr(window.shaping_context_item_offset, window.utf8.size()) ==
          window.utf8;
  const bool exact_source_range =
      window.window_offset <= line.size() &&
      window.utf8.size() <= line.size() - window.window_offset &&
      window.utf8 == line.substr(window.window_offset, window.utf8.size());
  const bool bounded_and_aligned =
      window.window_offset <= kRequestedOffset &&
      kRequestedOffset - window.window_offset < window.utf8.size() &&
      window.window_offset % emoji.size() == 0 &&
      window.utf8.size() <= LargeDocumentSource::kMaximumLineBytes &&
      context.size() <= 160 * 1024;
  source.stop();
  return check(item_matches_context && exact_source_range && bounded_and_aligned,
               "dense emoji window stays bounded, source-mapped, and on "
               "grapheme boundaries");
}

bool check_piece_table_byte_preservation(const std::string& document,
                                         const std::string& long_line,
                                         std::uint64_t long_line_bytes) {
  LargeDocumentPieceTable table(
      document.size(),
      [&document](std::uint64_t offset, std::span<char> destination,
                  std::size_t* bytes_read, std::int32_t* native_error) {
        if (bytes_read == nullptr || offset > document.size())
          return SourceError::out_of_range;
        if (native_error != nullptr) *native_error = 0;
        const std::size_t count = std::min<std::size_t>(
            destination.size(),
            document.size() - static_cast<std::size_t>(offset));
        if (count != 0)
          std::memcpy(destination.data(), document.data() + offset, count);
        *bytes_read = count;
        return SourceError::none;
      });
  table.set_line_count(4);

  const auto first = table.replace(0, 6, "prior", 1);
  if (!check(
          first.result == EditResult::applied && first.document_revision == 2,
          "piece table applies an edit before the long line"))
    return false;
  const auto second = table.replace(long_line_bytes + 7, 5, "after!!", 2);
  if (!check(
          second.result == EditResult::applied && second.document_revision == 3,
          "piece table applies an edit after the long line"))
    return false;

  std::string actual;
  actual.reserve(static_cast<std::size_t>(table.size_bytes()));
  std::array<char, 64 * 1024> buffer{};
  std::uint64_t offset = 0;
  while (offset < table.size_bytes()) {
    std::size_t count = 0;
    std::int32_t native_error = 0;
    const auto error = table.read(offset, buffer, &count, &native_error);
    if (!check(error == SourceError::none && count != 0,
               "read edited logical document in bounded chunks"))
      return false;
    actual.append(buffer.data(), count);
    offset += count;
  }

  const std::string expected = "prior\n" + long_line + "\nafter!!\nlast";
  return check(actual == expected,
               "edits outside the oversized row preserve every original byte");
}

std::uint64_t line_break_count(std::string_view text) {
  std::uint64_t count = 0;
  for (std::size_t index = 0; index < text.size(); ++index) {
    if (text[index] == '\r') {
      ++count;
      if (index + 1 < text.size() && text[index + 1] == '\n') ++index;
    } else if (text[index] == '\n') {
      ++count;
    }
  }
  return count;
}

bool check_large_piece_table_range_edit() {
  constexpr std::size_t kDocumentBytes = 3 * 1024 * 1024;
  constexpr std::size_t kChunkBytes = 64 * 1024;
  constexpr std::uint64_t kRemoveBytes = 2 * 1024 * 1024 + 777;
  constexpr std::uint64_t kEditOffset = 19;
  std::string document(kDocumentBytes, 'x');
  for (std::size_t offset = kChunkBytes; offset < document.size();
       offset += kChunkBytes) {
    document[offset - 1] = '\r';
    document[offset] = '\n';
    if (offset + 37 < document.size()) document[offset + 37] = '\n';
  }

  LargeDocumentPieceTable table(
      document.size(),
      [&document](std::uint64_t offset, std::span<char> destination,
                  std::size_t* bytes_read, std::int32_t* native_error) {
        if (bytes_read == nullptr || offset > document.size())
          return SourceError::out_of_range;
        if (native_error != nullptr) *native_error = 0;
        const std::size_t count = std::min<std::size_t>(
            destination.size(),
            document.size() - static_cast<std::size_t>(offset));
        if (count != 0)
          std::memcpy(destination.data(), document.data() + offset, count);
        *bytes_read = count;
        return SourceError::none;
      });
  table.set_line_count(line_break_count(document) + 1);

  std::string after = document;
  after.erase(static_cast<std::size_t>(kEditOffset),
              static_cast<std::size_t>(kRemoveBytes));
  const auto removed = table.replace(kEditOffset, kRemoveBytes, {}, 1);
  if (!check(removed.result == EditResult::applied && removed.undoable &&
                 removed.removed_bytes == kRemoveBytes &&
                 table.line_count() == line_break_count(after) + 1,
             "stream a multi-megabyte range removal and update CRLF line counts"))
    return false;

  const auto matches = [&table](std::string_view expected) {
    if (table.size_bytes() != expected.size()) return false;
    std::array<char, kChunkBytes> buffer{};
    std::uint64_t offset = 0;
    while (offset < table.size_bytes()) {
      std::size_t bytes_read = 0;
      std::int32_t native_error = 0;
      const SourceError error = table.read(offset, buffer, &bytes_read,
                                           &native_error);
      if (error != SourceError::none || bytes_read == 0 ||
          bytes_read > expected.size() - static_cast<std::size_t>(offset) ||
          std::memcmp(buffer.data(), expected.data() + offset, bytes_read) != 0)
        return false;
      offset += bytes_read;
    }
    return true;
  };
  if (!check(matches(after),
             "large-range removal preserves the exact surviving bytes"))
    return false;

  const auto undone = table.undo(2);
  if (!check(undone.result == EditResult::applied &&
                 table.line_count() == line_break_count(document) + 1 &&
                 matches(document),
             "undo restores a multi-megabyte removed range exactly"))
    return false;

  const auto redone = table.redo(3);
  return check(redone.result == EditResult::applied &&
                   table.line_count() == line_break_count(after) + 1 &&
                   matches(after),
               "redo restores the streamed large-range removal exactly");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2)
    return check(false, "expected the Meson build directory argument") ? 0 : 1;

  std::string long_line = "x";
  for (std::size_t index = 0; index < 2060; ++index)
    long_line.append("\xf0\x9f\x8c\x8d");
  long_line.append(" \xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7");
  const std::size_t long_line_bytes = long_line.size();
  const std::string document = "before\n" + long_line + "\nafter\nlast";
  const std::filesystem::path fixture =
      std::filesystem::path(argv[1]) /
      "plainroot-editor-large-document-oversized-line-fixture.txt";

  const bool source_ok =
      run_source_contract(fixture, document, long_line_bytes);
  const std::filesystem::path unicode_fixture =
      std::filesystem::path(argv[1]) /
      "plainroot-editor-large-document-unicode-summary-fixture.txt";
  const bool unicode_summary_ok = check_unicode_paragraph_summary(unicode_fixture);
  const std::filesystem::path emoji_fixture =
      std::filesystem::path(argv[1]) /
      "plainroot-editor-large-document-dense-emoji-fixture.txt";
  const bool emoji_window_ok = check_dense_emoji_window(emoji_fixture);
  const bool bytes_ok =
      check_piece_table_byte_preservation(document, long_line, long_line_bytes);
  const bool large_range_ok = check_large_piece_table_range_edit();
  std::error_code error;
  std::filesystem::remove(fixture, error);
  if (error) check(false, "remove oversized-line fixture");
  std::filesystem::remove(unicode_fixture, error);
  if (error) check(false, "remove Unicode paragraph summary fixture");
  std::filesystem::remove(emoji_fixture, error);
  if (error) check(false, "remove dense emoji fixture");

  return source_ok && unicode_summary_ok && emoji_window_ok && bytes_ok &&
                 large_range_ok &&
                 failures == 0
             ? 0
             : 1;
}
