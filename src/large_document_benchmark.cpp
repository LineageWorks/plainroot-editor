#include "large_document_benchmark.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "large_document_source_prototype.hpp"

namespace plainroot::editor::prototype {
namespace {
using Clock = std::chrono::steady_clock;
constexpr auto kTimeout = std::chrono::minutes(5);
constexpr std::uint32_t kPageLines = 16;

double elapsed_ms(Clock::time_point started) {
  return std::chrono::duration<double, std::milli>(Clock::now() - started)
      .count();
}

std::uint64_t process_memory_kib(std::string_view metric) {
  std::ifstream status("/proc/self/status");
  std::string line;
  while (std::getline(status, line)) {
    if (line.compare(0, metric.size(), metric) == 0) {
      std::size_t value_start = line.find_first_of("0123456789");
      if (value_start == std::string::npos) return 0;
      try {
        return std::stoull(line.substr(value_start));
      } catch (...) {
        return 0;
      }
    }
  }
  return 0;
}

void report_memory(std::string_view stage) {
  std::cout << "memory stage=" << stage
            << " current-rss-kib=" << process_memory_kib("VmRSS:")
            << " peak-rss-kib=" << process_memory_kib("VmHWM:") << '\n';
}

bool await_completion(LargeDocumentSource& source, std::uint64_t request_id,
                      ViewCompletion* completion) {
  if (completion == nullptr) return false;
  const auto deadline = Clock::now() + kTimeout;
  while (Clock::now() < deadline) {
    source.wait_for_completion(std::chrono::milliseconds(100));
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

bool benchmark_view(LargeDocumentSource& source, std::uint64_t first_line,
                    std::uint64_t revision, std::string_view label) {
  std::uint64_t request_id = 0;
  const auto started = Clock::now();
  const auto status =
      source.request_lines(first_line, kPageLines, revision, &request_id);
  if (status != RequestStatus::queued) {
    std::cerr << "benchmark view " << label
              << " rejected: " << static_cast<int>(status) << '\n';
    return false;
  }
  ViewCompletion completion;
  if (!await_completion(source, request_id, &completion)) {
    std::cerr << "benchmark view " << label << " timed out\n";
    return false;
  }
  if (completion.error != SourceError::none || completion.lines.empty()) {
    std::cerr << "benchmark view " << label
              << " failed: " << source_error_name(completion.error) << '\n';
    return false;
  }

  std::uint64_t text_bytes = 0;
  std::uint64_t oversized = 0;
  for (const auto& line : completion.lines) {
    text_bytes += line.utf8.size();
    oversized += line.oversized ? 1 : 0;
  }
  std::cout << "measure stage=viewport name=" << label
            << " first-line=" << first_line
            << " lines=" << completion.lines.size()
            << " materialized-bytes=" << text_bytes
            << " oversized-lines=" << oversized
            << " elapsed-ms=" << elapsed_ms(started) << '\n';
  return true;
}

}  // namespace

void report_large_document_memory_profile(
    std::string_view stage, const LargeDocumentMemoryProfile &profile) {
  std::cout << "tracked-memory stage=" << stage
            << " total-capacity-bytes=" << profile.total_capacity_bytes()
            << " path-string-capacity-bytes="
            << profile.path_string_capacity_bytes
            << " sparse-index-capacity-bytes="
            << profile.sparse_index_capacity_bytes
            << " inserted-text-capacity-bytes="
            << profile.inserted_text_capacity_bytes
            << " piece-descriptor-capacity-bytes="
            << profile.piece_descriptor_capacity_bytes
            << " history-capacity-bytes=" << profile.history_capacity_bytes
            << '\n';
}

bool run_large_document_benchmark(std::string_view path) {
  LargeDocumentSource source{std::string(path)};
  const auto open_started = Clock::now();
  if (!source.start()) {
    std::cerr << "could not start source worker\n";
    return false;
  }
  if (!source.wait_for_index(kTimeout)) {
    const auto progress = source.progress();
    std::cerr << "initial index did not complete: scanned="
              << progress.bytes_scanned
              << " bytes error=" << source_error_name(progress.error) << '\n';
    return false;
  }
  const auto index_progress = source.progress();
  if (index_progress.failed || !index_progress.index_complete ||
      !index_progress.line_count_exact) {
    std::cerr << "initial index failed\n";
    return false;
  }

  std::cout << "measure stage=initial-index elapsed-ms="
            << elapsed_ms(open_started)
            << " file-bytes=" << index_progress.source_size_bytes
            << " bytes-scanned=" << index_progress.bytes_scanned
            << " lines=" << index_progress.known_line_starts
            << " oversized-lines=" << index_progress.oversized_line_count
            << " sparse-index-bytes=" << index_progress.sparse_index_bytes
            << '\n';
  report_memory("initial-index");

  const std::uint64_t line_count = index_progress.known_line_starts;
  std::vector<std::pair<std::uint64_t, std::string_view>> pages{{1, "head"}};
  if (line_count > kPageLines) {
    const std::uint64_t middle = (line_count - kPageLines) / 2 + 1;
    const std::uint64_t tail = line_count - kPageLines + 1;
    if (middle != 1 && middle != tail) pages.emplace_back(middle, "middle");
    if (tail != 1 && tail != middle) pages.emplace_back(tail, "tail");
  }
  for (const auto& [first_line, label] : pages)
    if (!benchmark_view(source, first_line, 1, label)) return false;
  report_memory("viewports");

  if (index_progress.oversized_line_count != 0) {
    std::cout << "measure stage=edit-and-local-index-repair skipped="
                 "oversized-row-policy\n";
    const std::uint64_t midpoint = (line_count + 1) / 2;
    const bool viewed = benchmark_view(source, midpoint, 1, "midpoint");
    report_memory("complete");
    source.stop();
    report_large_document_memory_profile("source-after-index",
                                         source.memory_profile());
    return viewed;
  }

  std::uint64_t request_id = 0;
  const auto edit_started = Clock::now();
  if (source.request_replace(0, 0, "x", 1, &request_id) !=
      RequestStatus::queued) {
    std::cerr << "could not queue benchmark edit\n";
    return false;
  }
  ViewCompletion edit;
  if (!await_completion(source, request_id, &edit) ||
      edit.error != SourceError::none ||
      edit.edit.result != EditResult::applied) {
    std::cerr << "benchmark edit failed\n";
    return false;
  }
  const auto repaired = source.progress();
  if (repaired.failed || !repaired.index_complete) {
    std::cerr << "index repair failed after edit\n";
    return false;
  }
  std::cout << "measure stage=edit-and-local-index-repair elapsed-ms="
            << elapsed_ms(edit_started)
            << " revision=" << edit.edit.document_revision
            << " document-bytes=" << edit.edit.document_bytes
            << " lines=" << edit.edit.line_count
            << " bytes-reindexed=" << repaired.last_edit_reindex_bytes
            << " sparse-index-bytes=" << repaired.sparse_index_bytes << '\n';
  report_memory("after-edit");

  std::cout << "measure stage=post-edit-index-state"
            << " bytes-covered=" << repaired.bytes_scanned
            << " lines=" << repaired.known_line_starts
            << " oversized-lines=" << repaired.oversized_line_count
            << " sparse-index-bytes=" << repaired.sparse_index_bytes << '\n';
  report_memory("post-edit-index");

  const std::uint64_t edited_midpoint =
      (repaired.known_line_starts + 1) / 2;
  if (!benchmark_view(source, edited_midpoint, edit.edit.document_revision,
                      "post-edit-midpoint"))
    return false;
  report_memory("complete");
  source.stop();
  report_large_document_memory_profile("source-after-edit",
                                       source.memory_profile());
  return true;
}

}  // namespace plainroot::editor::prototype
