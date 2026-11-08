#include "large_document_benchmark.hpp"

#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

namespace plainroot::editor::prototype {
namespace {
using Clock = std::chrono::steady_clock;
constexpr auto kTimeout = std::chrono::minutes(10);
constexpr std::size_t kCompareChunkBytes = 64 * 1024;

double elapsed_ms(Clock::time_point started) {
  return std::chrono::duration<double, std::milli>(Clock::now() - started)
      .count();
}

std::uint64_t process_memory_kib(std::string_view metric) {
  std::ifstream status("/proc/self/status");
  std::string line;
  while (std::getline(status, line)) {
    if (line.compare(0, metric.size(), metric) != 0) continue;
    const std::size_t value_start = line.find_first_of("0123456789");
    if (value_start == std::string::npos) return 0;
    try {
      return std::stoull(line.substr(value_start));
    } catch (...) {
      return 0;
    }
  }
  return 0;
}

bool same_file(const std::filesystem::path &source,
               const std::filesystem::path &target) {
  std::error_code error;
  if (std::filesystem::equivalent(source, target, error)) return true;
  const auto absolute_source = std::filesystem::absolute(source, error);
  if (error) return false;
  const auto absolute_target = std::filesystem::absolute(target, error);
  return !error && absolute_source.lexically_normal() ==
                       absolute_target.lexically_normal();
}

bool files_equal_after_insert(std::string_view source_path,
                              std::string_view target_path,
                              char inserted_byte) {
  std::ifstream source(std::string(source_path), std::ios::binary);
  std::ifstream target(std::string(target_path), std::ios::binary);
  if (!source || !target) return false;

  std::array<char, 3> source_header{};
  source.read(source_header.data(), source_header.size());
  const auto header_size = source.gcount();
  const bool has_bom =
      header_size == 3 && static_cast<unsigned char>(source_header[0]) == 0xef &&
      static_cast<unsigned char>(source_header[1]) == 0xbb &&
      static_cast<unsigned char>(source_header[2]) == 0xbf;
  if (has_bom) {
    std::array<char, 3> target_header{};
    target.read(target_header.data(), target_header.size());
    if (target.gcount() != 3 || target_header != source_header) return false;
  } else {
    source.clear();
    source.seekg(0);
    if (!source) return false;
  }
  if (target.get() != inserted_byte) return false;

  std::array<char, kCompareChunkBytes> source_bytes{};
  std::array<char, kCompareChunkBytes> target_bytes{};
  while (true) {
    source.read(source_bytes.data(), source_bytes.size());
    target.read(target_bytes.data(), target_bytes.size());
    const auto source_count = source.gcount();
    const auto target_count = target.gcount();
    if (source_count != target_count ||
        !std::equal(source_bytes.begin(),
                    source_bytes.begin() + source_count,
                    target_bytes.begin()))
      return false;
    if (source_count == 0) return source.eof() && target.eof();
    if (source_count < static_cast<std::streamsize>(source_bytes.size()))
      return source.eof() && target.eof();
  }
}

bool await_request(LargeDocumentSource &source, std::uint64_t request_id,
                   ViewCompletion *completion) {
  if (completion == nullptr) return false;
  const auto deadline = Clock::now() + kTimeout;
  while (Clock::now() < deadline) {
    (void)source.wait_for_completion(std::chrono::milliseconds(100));
    ViewCompletion candidate;
    while (source.take_completion(&candidate)) {
      if (candidate.request_id == request_id) {
        *completion = std::move(candidate);
        return true;
      }
    }
  }
  return false;
}
}  // namespace

bool run_large_document_save_benchmark(std::string_view source_path,
                                       std::string_view target_path) {
  if (source_path.empty() || target_path.empty() ||
      same_file(std::filesystem::path(source_path),
                std::filesystem::path(target_path))) {
    std::cerr << "save benchmark requires distinct source and target files\n";
    return false;
  }

  LargeDocumentSource source{std::string(source_path)};
  const auto index_started = Clock::now();
  if (!source.start() || !source.wait_for_index(kTimeout)) {
    const auto progress = source.progress();
    std::cerr << "save benchmark source indexing failed: scanned="
              << progress.bytes_scanned << " bytes error="
              << source_error_name(progress.error) << '\n';
    return false;
  }
  const auto progress = source.progress();
  if (progress.failed || !progress.index_complete) {
    std::cerr << "save benchmark source index is incomplete\n";
    return false;
  }
  std::cout << "measure stage=save-source-index elapsed-ms="
            << elapsed_ms(index_started)
            << " file-bytes=" << progress.source_size_bytes
            << " lines=" << progress.known_line_starts
            << " sparse-index-bytes=" << progress.sparse_index_bytes << '\n'
            << "memory stage=save-source-index current-rss-kib="
            << process_memory_kib("VmRSS:")
            << " peak-rss-kib=" << process_memory_kib("VmHWM:") << '\n';

  std::uint64_t request_id = 0;
  const auto edit_started = Clock::now();
  if (source.request_replace(0, 0, "x", progress.document_revision,
                             &request_id) != RequestStatus::queued) {
    std::cerr << "save benchmark edit request was rejected\n";
    return false;
  }
  ViewCompletion edit;
  if (!await_request(source, request_id, &edit) ||
      edit.kind != CompletionKind::edit || edit.error != SourceError::none ||
      edit.edit.result != EditResult::applied) {
    std::cerr << "save benchmark edit failed\n";
    return false;
  }
  std::cout << "measure stage=prefix-edit elapsed-ms="
            << elapsed_ms(edit_started)
            << " revision=" << edit.document_revision
            << " document-bytes=" << edit.edit.document_bytes << '\n'
            << "memory stage=after-prefix-edit current-rss-kib="
            << process_memory_kib("VmRSS:")
            << " peak-rss-kib=" << process_memory_kib("VmHWM:") << '\n';

  const auto save_started = Clock::now();
  if (source.request_save_as(target_path, edit.document_revision, false,
                             &request_id) != RequestStatus::queued) {
    std::cerr << "save benchmark request was rejected\n";
    return false;
  }
  ViewCompletion completion;
  if (!await_request(source, request_id, &completion) ||
      completion.kind != CompletionKind::save_as ||
      completion.error != SourceError::none || !completion.save_committed) {
    std::cerr << "save benchmark failed: result=" << completion.save_result
              << " source-changed=" << completion.source_changed << '\n';
    return false;
  }
  std::cout << "measure stage=streaming-save elapsed-ms="
            << elapsed_ms(save_started)
            << " target-bytes=" << edit.edit.document_bytes
            << " result=" << completion.save_result << '\n'
            << "memory stage=after-save current-rss-kib="
            << process_memory_kib("VmRSS:")
            << " peak-rss-kib=" << process_memory_kib("VmHWM:") << '\n';

  const auto verify_started = Clock::now();
  if (!files_equal_after_insert(source_path, target_path, 'x')) {
    std::cerr << "save benchmark output differs from the edited source\n";
    return false;
  }
  std::cout << "measure stage=byte-verification elapsed-ms="
            << elapsed_ms(verify_started) << " exact=yes\n";
  return true;
}
}  // namespace plainroot::editor::prototype
