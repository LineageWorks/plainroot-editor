#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace {
using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;

constexpr std::uint64_t kDocumentBytes = 256ULL * 1024ULL * 1024ULL;
constexpr std::string_view kBom = "\xef\xbb\xbf";
constexpr std::uint64_t kLineCount = kDocumentBytes / 64;
constexpr std::size_t kChunkBytes = 64 * 1024;
constexpr std::uint64_t kEditLine = kLineCount / 2;
constexpr std::size_t kEditColumn = 17;

struct Fixture final {
  std::filesystem::path source;
  std::filesystem::path saved;

  ~Fixture() {
    std::error_code ignored;
    std::filesystem::remove(source, ignored);
    std::filesystem::remove(saved, ignored);
  }
};

bool check(bool condition, std::string_view message) {
  if (condition)
    return true;
  std::cerr << "FAIL: " << message << '\n';
  return false;
}

std::string make_line(std::uint64_t line_number, std::size_t length) {
  std::string line(length, static_cast<char>('a' + line_number % 26));
  for (std::size_t index = 0; index < 8; ++index) {
    line[length - 1 - index] = static_cast<char>('0' + line_number % 10);
    line_number /= 10;
  }
  return line;
}

std::string_view line_ending(std::uint64_t line_number) {
  if (line_number == kLineCount)
    return {};
  switch (line_number % 3) {
    case 0: return "\r\n";
    case 1: return "\n";
    default: return "\r";
  }
}

std::size_t line_content_length(std::uint64_t line_number) {
  return line_number == kLineCount ? 64 - kBom.size()
                                  : 64 - line_ending(line_number).size();
}

bool write_fixture(const std::filesystem::path &path) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output)
    return false;

  std::string pending;
  pending.reserve(kChunkBytes + 64);
  pending.append(kBom);
  std::array<char, 64> line{};
  for (std::uint64_t line_number = 1; line_number <= kLineCount;
       ++line_number) {
    const std::size_t content_length = line_content_length(line_number);
    std::fill_n(line.begin(), content_length,
                static_cast<char>('a' + line_number % 26));
    std::uint64_t suffix = line_number;
    for (std::size_t index = 0; index < 8; ++index) {
      line[content_length - 1 - index] = static_cast<char>('0' + suffix % 10);
      suffix /= 10;
    }
    pending.append(line.data(), content_length);
    pending.append(line_ending(line_number));

    if (pending.size() >= kChunkBytes) {
      output.write(pending.data(),
                   static_cast<std::streamsize>(pending.size()));
      if (!output)
        return false;
      pending.clear();
    }
  }
  if (!pending.empty())
    output.write(pending.data(), static_cast<std::streamsize>(pending.size()));
  output.close();

  std::error_code error;
  const auto actual_size = std::filesystem::file_size(path, error);
  return output && !error && actual_size == kDocumentBytes;
}

bool await_request(LargeDocumentSource &source, std::uint64_t request_id,
                   ViewCompletion *result) {
  if (result == nullptr)
    return false;
  const auto deadline = std::chrono::steady_clock::now() + 180s;
  while (std::chrono::steady_clock::now() < deadline) {
    source.wait_for_completion(20ms);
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

bool read_and_verify_lines(LargeDocumentSource &source,
                           std::uint64_t first_line) {
  std::uint64_t request_id = 0;
  if (source.request_lines(first_line, 16, 1, &request_id) !=
      RequestStatus::queued)
    return false;

  ViewCompletion completion;
  if (!await_request(source, request_id, &completion) ||
      completion.error != SourceError::none ||
      completion.document_revision != 1 || !completion.range_complete ||
      completion.lines.size() != 16)
    return false;

  for (std::size_t index = 0; index < completion.lines.size(); ++index) {
    const std::uint64_t line_number = first_line + index;
    const auto &line = completion.lines[index];
    const std::size_t content_length = line_content_length(line_number);
    if (line.line_number != line_number || line.oversized || line.windowed ||
        line.document_byte_offset != (line_number - 1) * 64 ||
        line.utf8 != make_line(line_number, content_length))
      return false;
  }
  return true;
}

bool files_match_with_edit(const std::filesystem::path &source_path,
                           const std::filesystem::path &saved_path,
                           std::uint64_t edited_offset) {
  std::ifstream source(source_path, std::ios::binary);
  std::ifstream saved(saved_path, std::ios::binary);
  if (!source || !saved)
    return false;

  std::array<char, kChunkBytes> source_chunk{};
  std::array<char, kChunkBytes> saved_chunk{};
  std::uint64_t offset = 0;
  while (true) {
    source.read(source_chunk.data(),
                static_cast<std::streamsize>(source_chunk.size()));
    saved.read(saved_chunk.data(),
               static_cast<std::streamsize>(saved_chunk.size()));
    const auto source_count = source.gcount();
    const auto saved_count = saved.gcount();
    if (source_count != saved_count || source_count < 0)
      return false;

    for (std::streamsize index = 0; index < source_count; ++index) {
      const std::uint64_t byte_offset =
          offset + static_cast<std::uint64_t>(index);
      const char expected = byte_offset == edited_offset
                                ? 'Z'
                                : source_chunk[static_cast<std::size_t>(index)];
      if (saved_chunk[static_cast<std::size_t>(index)] != expected)
        return false;
    }
    offset += static_cast<std::uint64_t>(source_count);
    if (source_count == 0)
      return source.eof() && saved.eof();
    if (source.bad() || saved.bad())
      return false;
  }
}

} // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "usage: large-document-many-lines-256m-test BUILD_DIR\n";
    return 2;
  }

  const std::filesystem::path build_dir(argv[1]);
  Fixture fixture{build_dir / "plainroot-editor-many-lines-256m.txt",
                  build_dir / "plainroot-editor-many-lines-256m-saved.txt"};
  std::error_code error;
  std::filesystem::remove(fixture.source, error);
  error.clear();
  std::filesystem::remove(fixture.saved, error);

  if (!check(write_fixture(fixture.source),
             "write exact 256 MiB fixture with over four million rows"))
    return 1;

  LargeDocumentSource source(fixture.source.string());
  if (!check(source.start(), "start the 256 MiB many-lines source") ||
      !check(source.wait_for_index(180s), "index all 256 MiB short lines"))
    return 1;

  const auto progress = source.progress();
  if (!check(progress.index_complete && progress.line_count_exact &&
                 progress.known_line_starts == kLineCount &&
                 progress.indexed_line_starts == kLineCount &&
                 progress.source_size_bytes == kDocumentBytes - kBom.size(),
             "index reports the exact logical byte and row counts, excluding the BOM"))
    return 1;

  const auto memory_before_edit = source.memory_profile();
  if (!check(memory_before_edit.sparse_index_capacity_bytes <=
                 2U * 1024U * 1024U,
             "sparse index for over four million rows stays below 2 MiB"))
    return 1;

  if (!check(read_and_verify_lines(source, 1),
             "navigate to the first 16 rows") ||
      !check(read_and_verify_lines(source, kLineCount / 2),
             "navigate to and verify 16 middle rows") ||
      !check(read_and_verify_lines(source, kLineCount - 15),
             "navigate to and verify the final 16 rows"))
    return 1;

  const std::uint64_t edited_offset = (kEditLine - 1) * 64 + kEditColumn;
  std::uint64_t edit_id = 0;
  if (!check(source.request_replace(edited_offset, 1, "Z", 1, &edit_id) ==
                 RequestStatus::queued,
             "queue a bounded edit in an ordinary middle row"))
    return 1;
  ViewCompletion edited;
  const bool edit_completed = await_request(source, edit_id, &edited);
  if (!check(edit_completed &&
                 edited.error == SourceError::none &&
                 edited.edit.result ==
                     plainroot::editor::prototype::EditResult::applied &&
                 edited.document_revision == 2,
             "edit the middle row without changing the document size")) {
    std::cerr << "completed=" << edit_completed
              << " source_error=" << static_cast<int>(edited.error)
              << " edit_result=" << static_cast<int>(edited.edit.result)
              << " revision=" << edited.document_revision << '\n';
    return 1;
  }

  std::uint64_t save_id = 0;
  if (!check(source.request_save_as(fixture.saved.string(), 2, false,
                                    &save_id) == RequestStatus::queued,
             "queue an asynchronous Save As of the edited 256 MiB file"))
    return 1;
  ViewCompletion saved;
  if (!check(await_request(source, save_id, &saved) &&
                 saved.error == SourceError::none && saved.save_committed &&
                 saved.save_result == PLAINROOT_CORE_FS_OK,
             "save the indexed and edited many-lines document"))
    return 1;

  const auto saved_size = std::filesystem::file_size(fixture.saved, error);
  const auto memory_after_save = source.memory_profile();
  const bool exact_save =
      !error && saved_size == kDocumentBytes &&
      files_match_with_edit(fixture.source, fixture.saved,
                            edited_offset + kBom.size());
  source.stop();

  if (!check(exact_save,
             "saved output preserves the BOM and mixed line endings around the edit"))
    return 1;

  std::cout << "256 MiB / " << kLineCount
            << " ordinary-line workload passed: sparse-index-bytes="
            << memory_after_save.sparse_index_capacity_bytes
            << " source-model-capacity-bytes="
            << memory_after_save.total_capacity_bytes() << '\n';
  return 0;
}
