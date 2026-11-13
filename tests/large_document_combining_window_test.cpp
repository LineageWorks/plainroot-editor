#include "large_document_source_prototype.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::ViewCompletion;

bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

struct RemoveFixture final {
  explicit RemoveFixture(std::filesystem::path value)
      : path(std::move(value)) {}
  ~RemoveFixture() {
    std::error_code error;
    std::filesystem::remove(path, error);
  }

  std::filesystem::path path;
};

bool write_fixture(const std::filesystem::path &path) {
  constexpr std::size_t target_bytes = 1024 * 1024;
  constexpr std::string_view arabic_letter_with_mark = "\xd8\xa8\xd9\x91";
  constexpr std::size_t chunk_bytes = 64 * 1024;
  static_assert(chunk_bytes % arabic_letter_with_mark.size() == 0);

  std::string chunk;
  try {
    chunk.reserve(chunk_bytes);
    while (chunk.size() < chunk_bytes)
      chunk.append(arabic_letter_with_mark);
  } catch (...) {
    return false;
  }

  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  for (std::size_t written = 0; written < target_bytes;
       written += chunk.size()) {
    output.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    if (!output) return false;
  }
  output.close();
  return static_cast<bool>(output);
}

bool wait_for_completion(LargeDocumentSource &source, std::uint64_t request_id,
                         ViewCompletion *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 15s;
  while (std::chrono::steady_clock::now() < deadline) {
    (void)source.wait_for_completion(100ms);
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

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const std::filesystem::path path =
      std::filesystem::path(argv[1]) / "large-document-combining-window.txt";
  const RemoveFixture remove_fixture(path);
  if (!check(write_fixture(path),
             "writes a long Arabic line with a mark after every letter"))
    return 1;

  LargeDocumentSource source(path.string());
  if (!check(source.start(), "starts the source worker") ||
      !check(source.wait_for_index(15s) && source.progress().index_complete,
             "indexes the long combining paragraph"))
    return 1;

  constexpr std::uint64_t requested_offset = 512 * 1024 + 2;
  std::uint64_t request_id = 0;
  if (!check(source.request_line_window(
                 1, 1, 1, requested_offset,
                 source.progress().document_revision, &request_id) ==
                 RequestStatus::queued,
             "queues a distant bounded line window"))
    return 1;

  ViewCompletion completion;
  if (!check(wait_for_completion(source, request_id, &completion),
             "receives the distant line-window response") ||
      !check(completion.error == plainroot::editor::prototype::SourceError::none &&
                 completion.lines.size() == 1,
             "a long combining sequence does not reject the bounded window"))
    return 1;

  const auto &line = completion.lines.front();
  if (!check(line.windowed && !line.utf8.empty() &&
                 line.utf8.size() <= LargeDocumentSource::kMaximumLineBytes,
             "returns bounded editable text") ||
      !check(line.window_offset == requested_offset - 2 &&
                 line.window_offset + line.utf8.size() <= line.byte_length,
             "snaps the request to its preceding grapheme boundary") ||
      !check(line.shaping_context_utf8.size() <= 160 * 1024,
             "keeps continuous-joining shaping context bounded") ||
      !check(!line.shaping_context_utf8.empty() &&
                 line.shaping_context_item_offset <=
                     line.shaping_context_utf8.size(),
             "returns shaping context with a valid item offset") ||
      !check(std::string_view(line.shaping_context_utf8)
                     .substr(line.shaping_context_item_offset,
                             line.utf8.size()) == line.utf8,
             "maps the visible window into its shaping context"))
    return 1;

  std::ifstream input(path, std::ios::binary);
  if (!check(static_cast<bool>(input), "reopens the UTF-8 source file"))
    return 1;
  input.seekg(static_cast<std::streamoff>(line.document_byte_offset +
                                         line.window_offset));
  std::string expected(line.utf8.size(), '\0');
  input.read(expected.data(), static_cast<std::streamsize>(expected.size()));
  if (!check(static_cast<bool>(input) && expected == line.utf8,
             "preserves exact UTF-8 bytes in the bounded window"))
    return 1;

  source.stop();
  return 0;
}
