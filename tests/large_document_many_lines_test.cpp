#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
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

constexpr std::uint64_t kDocumentBytes = 16ULL * 1024 * 1024;
constexpr std::uint64_t kLineCount = 400'000;
constexpr std::uint64_t kLongContentLines = 377'216;
constexpr std::size_t kExpectedIndexBudget = 1024 * 1024;

struct Fixture final {
  std::filesystem::path path;
  ~Fixture() {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
  }
};

bool check(bool condition, std::string_view message) {
  if (!condition)
    std::cerr << "FAIL: " << message << '\n';
  return condition;
}

std::string make_line(std::uint64_t line_number, std::size_t content_length) {
  std::string line(content_length, static_cast<char>('a' + line_number % 26));
  char suffix[7]{};
  std::snprintf(suffix, sizeof(suffix), "%06llu",
                static_cast<unsigned long long>(line_number));
  line.replace(content_length - 6, 6, suffix);
  return line;
}

bool write_fixture(const std::filesystem::path &path) {
  constexpr std::size_t kFlushBytes = 64 * 1024;
  std::string pending;
  pending.reserve(kFlushBytes + 42);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output)
    return false;

  for (std::uint64_t line_number = 1; line_number <= kLineCount;
       ++line_number) {
    const std::size_t content_length =
        line_number <= kLongContentLines || line_number == kLineCount ? 41 : 40;
    pending.append(make_line(line_number, content_length));
    if (line_number != kLineCount)
      pending.push_back('\n');
    if (pending.size() >= kFlushBytes) {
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
  const auto deadline = std::chrono::steady_clock::now() + 30s;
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

bool read_lines(LargeDocumentSource &source, std::uint64_t first_line,
                ViewCompletion *completion) {
  std::uint64_t request_id = 0;
  return source.request_lines(first_line, 16, 1, &request_id) ==
             RequestStatus::queued &&
         await_request(source, request_id, completion);
}

bool verify_view(const ViewCompletion &completion, std::uint64_t first_line) {
  if (completion.error != SourceError::none ||
      completion.document_revision != 1 || !completion.range_complete ||
      completion.lines.size() != 16)
    return false;
  for (std::size_t index = 0; index < completion.lines.size(); ++index) {
    const std::uint64_t line_number = first_line + index;
    const auto &line = completion.lines[index];
    const std::size_t content_length =
        line_number <= kLongContentLines || line_number == kLineCount ? 41 : 40;
    const std::uint64_t long_lines_before =
        std::min(line_number - 1, kLongContentLines);
    const std::uint64_t middle_lines_before =
        std::min(line_number - 1, kLineCount - 1) - long_lines_before;
    const std::uint64_t expected_offset =
        long_lines_before * 42 + middle_lines_before * 41;
    if (line.line_number != line_number || line.oversized || line.windowed ||
        line.document_byte_offset != expected_offset ||
        line.utf8 != make_line(line_number, content_length))
      return false;
  }
  return true;
}
} // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "usage: large-document-many-lines-test BUILD_DIR\n";
    return 2;
  }

  Fixture fixture{std::filesystem::path(argv[1]) /
                  "plainroot-editor-many-lines-16m.txt"};
  if (!check(write_fixture(fixture.path),
             "write an exact 16 MiB fixture with 400,000 lines"))
    return 1;

  LargeDocumentSource source(fixture.path.string());
  if (!check(source.start(), "start the large-document source") ||
      !check(source.wait_for_index(90s), "index all short lines"))
    return 1;

  const auto progress = source.progress();
  const bool index_ok = progress.index_complete && progress.line_count_exact &&
                        progress.known_line_starts == kLineCount &&
                        progress.indexed_line_starts == kLineCount &&
                        progress.source_size_bytes == kDocumentBytes;
  if (!check(index_ok, "index reports the exact file size and line count"))
    return 1;

  const auto memory = source.memory_profile();
  if (!check(memory.sparse_index_capacity_bytes <= kExpectedIndexBudget,
             "400,000-line sparse index stays below 1 MiB"))
    return 1;

  ViewCompletion first;
  ViewCompletion middle;
  ViewCompletion tail;
  if (!check(read_lines(source, 1, &first) && verify_view(first, 1),
             "read and verify the first 16 lines") ||
      !check(read_lines(source, kLineCount / 2, &middle) &&
                 verify_view(middle, kLineCount / 2),
             "navigate to and verify the middle 16 lines") ||
      !check(read_lines(source, kLineCount - 15, &tail) &&
                 verify_view(tail, kLineCount - 15),
             "navigate to and verify the final 16 lines"))
    return 1;

  std::cout << "16 MiB / 400,000-line profile passed: sparse-index-bytes="
            << memory.sparse_index_capacity_bytes << '\n';
  return 0;
}
