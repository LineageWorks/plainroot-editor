#include "large_document_source_prototype.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;

struct RemoveFixture final {
  explicit RemoveFixture(std::filesystem::path value)
      : path(std::move(value)) {}
  ~RemoveFixture() {
    std::error_code error;
    std::filesystem::remove(path, error);
  }

  std::filesystem::path path;
};

bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

bool write_fixture(const std::filesystem::path &path,
                   const std::string &bytes) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  output.close();
  return static_cast<bool>(output);
}

bool read_fixture(const std::filesystem::path &path, std::string *bytes) {
  if (bytes == nullptr) return false;
  std::ifstream input(path, std::ios::binary);
  if (!input) return false;
  bytes->assign(std::istreambuf_iterator<char>(input),
                std::istreambuf_iterator<char>());
  return !input.bad();
}

bool wait_for_completion(LargeDocumentSource &source, std::uint64_t request_id,
                         ViewCompletion *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 10s;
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

bool rejects_without_modifying(const std::filesystem::path &path,
                               const std::string &bytes,
                               std::string_view description) {
  const RemoveFixture remove_fixture(path);
  if (!check(write_fixture(path, bytes),
             std::string("writes ") + std::string(description)))
    return false;

  LargeDocumentSource source(path.string());
  if (!check(source.start(), "starts invalid-text source") ||
      !check(source.wait_for_index(10s),
             "finishes scanning invalid-text source"))
    return false;
  const auto progress = source.progress();
  source.stop();

  std::string saved_bytes;
  return check(progress.failed && !progress.index_complete &&
                   progress.error == SourceError::invalid_text,
               std::string(description) + " is rejected as invalid text") &&
         check(read_fixture(path, &saved_bytes) && saved_bytes == bytes,
               "rejection leaves the original bytes unchanged");
}

bool accepts_chunk_split_codepoint(const std::filesystem::path &path) {
  const RemoveFixture remove_fixture(path);
  std::string bytes(64 * 1024 - 1, 'a');
  constexpr std::string_view emoji = "\xf0\x9f\x98\x80";
  bytes.append(emoji);
  bytes.push_back('z');
  if (!check(write_fixture(path, bytes),
             "writes a valid UTF-8 code point across the scan boundary"))
    return false;

  LargeDocumentSource source(path.string());
  if (!check(source.start(), "starts valid boundary source") ||
      !check(source.wait_for_index(10s), "indexes valid boundary source"))
    return false;
  const auto progress = source.progress();
  if (!check(progress.index_complete && !progress.failed &&
                 progress.error == SourceError::none,
             "valid UTF-8 split between scan chunks is accepted"))
    return false;

  std::uint64_t request_id = 0;
  if (!check(source.request_line_window(1, 1, 1, 64 * 1024 - 1,
                                        progress.document_revision,
                                        &request_id) == RequestStatus::queued,
             "queues a viewport around the split code point"))
    return false;
  ViewCompletion completion;
  if (!check(wait_for_completion(source, request_id, &completion),
             "receives the split-code-point viewport") ||
      !check(completion.error == SourceError::none &&
                 completion.lines.size() == 1 &&
                 completion.lines.front().utf8.find(emoji) !=
                     std::string::npos,
             "viewport preserves the complete UTF-8 sequence"))
    return false;

  source.stop();
  std::string saved_bytes;
  return check(read_fixture(path, &saved_bytes) && saved_bytes == bytes,
               "valid boundary scanning leaves the original bytes unchanged");
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const std::filesystem::path directory(argv[1]);
  bool ok = accepts_chunk_split_codepoint(
      directory / "large-document-utf8-chunk-boundary.txt");

  std::string invalid_chunk_boundary(64 * 1024, 'a');
  invalid_chunk_boundary.push_back(static_cast<char>(0xff));
  invalid_chunk_boundary.push_back('z');
  ok &= rejects_without_modifying(
      directory / "large-document-invalid-utf8-chunk-boundary.txt",
      invalid_chunk_boundary, "invalid UTF-8 after a full scan chunk");

  std::string truncated = "valid-prefix";
  truncated.append("\xe2\x82", 2);
  ok &= rejects_without_modifying(
      directory / "large-document-truncated-utf8.txt", truncated,
      "truncated UTF-8 at end of file");

  std::string overlong;
  overlong.append("\xc0\xaf", 2);
  ok &= rejects_without_modifying(
      directory / "large-document-overlong-utf8.txt", overlong,
      "overlong UTF-8 sequence");

  std::string surrogate;
  surrogate.append("\xed\xa0\x80", 3);
  ok &= rejects_without_modifying(
      directory / "large-document-surrogate-utf8.txt", surrogate,
      "UTF-8 encoding of a surrogate code point");

  std::string out_of_range;
  out_of_range.append("\xf4\x90\x80\x80", 4);
  ok &= rejects_without_modifying(
      directory / "large-document-out-of-range-utf8.txt", out_of_range,
      "UTF-8 code point above U+10FFFF");

  std::string embedded_nul("valid-prefix\0suffix", 19);
  ok &= rejects_without_modifying(
      directory / "large-document-embedded-nul.txt", embedded_nul,
      "embedded NUL byte");

  return ok ? 0 : 1;
}
