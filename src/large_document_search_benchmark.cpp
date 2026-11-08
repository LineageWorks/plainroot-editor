#include "large_document_benchmark.hpp"

#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace plainroot::editor::prototype {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kIndexTimeout = std::chrono::minutes(10);
constexpr auto kRequestTimeout = std::chrono::minutes(5);
constexpr std::uint64_t kMiB = 1024 * 1024;
constexpr std::string_view kAbsentNeedle =
    "PLAINROOT_SEARCH_BENCHMARK_ABSENT_5c7a31e2";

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

bool await_request(LargeDocumentSource &source, std::uint64_t request_id,
                   ViewCompletion *completion) {
  if (completion == nullptr) return false;
  const auto deadline = Clock::now() + kRequestTimeout;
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

double percentile(std::vector<double> values, double fraction) {
  if (values.empty()) return 0.0;
  std::sort(values.begin(), values.end());
  const auto rank = static_cast<std::size_t>(
      std::ceil(fraction * static_cast<double>(values.size())));
  return values[std::max<std::size_t>(rank, 1) - 1];
}

bool run_full_scan_samples(LargeDocumentSource &source,
                           std::uint64_t revision,
                           std::uint64_t document_bytes,
                           std::uint32_t sample_count,
                           std::vector<double> *elapsed_samples) {
  if (elapsed_samples == nullptr) return false;
  try {
    elapsed_samples->reserve(sample_count);
  } catch (...) {
    std::cerr << "could not allocate search benchmark samples\n";
    return false;
  }

  for (std::uint32_t sample = 1; sample <= sample_count; ++sample) {
    std::uint64_t request_id = 0;
    const auto started = Clock::now();
    const auto queued = source.request_find_next(
        kAbsentNeedle, 0, 1, revision, &request_id);
    if (queued != RequestStatus::queued) {
      std::cerr << "full-scan search request rejected: "
                << static_cast<int>(queued) << '\n';
      return false;
    }
    ViewCompletion completion;
    if (!await_request(source, request_id, &completion)) {
      std::cerr << "full-scan search timed out\n";
      return false;
    }
    const double elapsed = elapsed_ms(started);
    if (completion.kind != CompletionKind::find_next ||
        completion.error != SourceError::none || completion.match_found ||
        completion.search_bytes_scanned != document_bytes) {
      std::cerr << "full-scan search did not scan the complete fixture: error="
                << source_error_name(completion.error)
                << " match=" << (completion.match_found ? 1 : 0)
                << " bytes=" << completion.search_bytes_scanned << '/'
                << document_bytes << '\n';
      return false;
    }
    elapsed_samples->push_back(elapsed);
    std::cout << "measure stage=search-full-scan sample=" << sample
              << " elapsed-ms=" << elapsed
              << " bytes=" << completion.search_bytes_scanned << '\n';
  }
  return true;
}

bool run_cancellation_samples(LargeDocumentSource &source,
                              std::uint64_t revision,
                              std::uint64_t document_bytes,
                              std::uint32_t sample_count,
                              std::vector<double> *elapsed_samples) {
  if (elapsed_samples == nullptr) return false;
  if (document_bytes < 2 * kMiB) {
    std::cout << "measure stage=search-cancel skipped=fixture-under-2mib"
              << " file-bytes=" << document_bytes << '\n';
    return true;
  }

  const std::uint64_t progress_threshold = kMiB;
  try {
    elapsed_samples->reserve(sample_count);
  } catch (...) {
    std::cerr << "could not allocate cancellation benchmark samples\n";
    return false;
  }

  for (std::uint32_t sample = 1; sample <= sample_count; ++sample) {
    std::uint64_t request_id = 0;
    if (source.request_find_next(kAbsentNeedle, 0, 1, revision, &request_id) !=
        RequestStatus::queued) {
      std::cerr << "cancellation search request was rejected\n";
      return false;
    }

    const auto progress_deadline = Clock::now() + std::chrono::seconds(30);
    SourceProgress observed;
    bool search_started = false;
    while (Clock::now() < progress_deadline) {
      observed = source.progress();
      if (observed.search_active) {
        search_started = true;
        if (observed.search_bytes_scanned >= progress_threshold) break;
      } else if (search_started) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!search_started || !observed.search_active ||
        observed.search_bytes_scanned < progress_threshold) {
      ViewCompletion completed;
      if (!await_request(source, request_id, &completed)) {
        std::cerr << "could not observe cancellation search completion\n";
        return false;
      }
      if (completed.error == SourceError::none && !completed.match_found) {
        std::cout << "measure stage=search-cancel sample=" << sample
                  << " skipped=search-finished-before-cancel bytes="
                  << completed.search_bytes_scanned << '\n';
        continue;
      }
      std::cerr << "search failed before cancellation: "
                << source_error_name(completed.error) << '\n';
      return false;
    }

    const auto cancel_started = Clock::now();
    if (!source.cancel_find_next(request_id)) {
      ViewCompletion completed;
      if (!await_request(source, request_id, &completed)) {
        std::cerr << "could not observe search after cancellation race\n";
        return false;
      }
      if (completed.error == SourceError::none && !completed.match_found) {
        std::cout << "measure stage=search-cancel sample=" << sample
                  << " skipped=search-finished-at-cancel bytes="
                  << completed.search_bytes_scanned << '\n';
        continue;
      }
      std::cerr << "search failed at cancellation boundary: "
                << source_error_name(completed.error) << '\n';
      return false;
    }

    ViewCompletion completion;
    if (!await_request(source, request_id, &completion)) {
      std::cerr << "cancelled search did not complete\n";
      return false;
    }
    const double elapsed = elapsed_ms(cancel_started);
    if (completion.kind != CompletionKind::find_next ||
        completion.error != SourceError::cancelled || completion.match_found ||
        completion.search_bytes_scanned >= document_bytes) {
      std::cerr << "search cancellation did not stop the scan: error="
                << source_error_name(completion.error)
                << " bytes=" << completion.search_bytes_scanned << '/'
                << document_bytes << '\n';
      return false;
    }
    elapsed_samples->push_back(elapsed);
    std::cout << "measure stage=search-cancel sample=" << sample
              << " cancel-latency-ms=" << elapsed
              << " observed-bytes=" << observed.search_bytes_scanned
              << " completed-bytes=" << completion.search_bytes_scanned
              << " total-bytes=" << document_bytes << '\n';
  }
  return true;
}

void report_distribution(std::string_view stage,
                         const std::vector<double> &samples) {
  if (samples.empty()) {
    std::cout << "measure stage=" << stage << " samples=0\n";
    return;
  }
  std::cout << "measure stage=" << stage << " samples=" << samples.size()
            << " p50-ms=" << percentile(samples, 0.50)
            << " p95-ms=" << percentile(samples, 0.95)
            << " max-ms=" << *std::max_element(samples.begin(), samples.end())
            << '\n';
}

void report_memory(std::string_view stage) {
  std::cout << "memory stage=" << stage
            << " current-rss-kib=" << process_memory_kib("VmRSS:")
            << " peak-rss-kib=" << process_memory_kib("VmHWM:") << '\n';
}

}  // namespace

bool run_large_document_search_benchmark(std::string_view path,
                                         std::uint32_t samples) {
  if (path.empty() || samples == 0) {
    std::cerr << "search benchmark requires a file and positive sample count\n";
    return false;
  }

  LargeDocumentSource source{std::string(path)};
  const auto index_started = Clock::now();
  if (!source.start() || !source.wait_for_index(kIndexTimeout)) {
    const auto progress = source.progress();
    std::cerr << "search benchmark source indexing failed: scanned="
              << progress.bytes_scanned << " bytes error="
              << source_error_name(progress.error) << '\n';
    return false;
  }
  const auto indexed = source.progress();
  if (indexed.failed || !indexed.index_complete || !indexed.size_known) {
    std::cerr << "search benchmark requires a complete source index\n";
    return false;
  }
  std::cout << "measure stage=search-index elapsed-ms="
            << elapsed_ms(index_started)
            << " file-bytes=" << indexed.source_size_bytes
            << " lines=" << indexed.known_line_starts
            << " sparse-index-bytes=" << indexed.sparse_index_bytes << '\n';
  report_memory("search-index");

  std::vector<double> full_scan_samples;
  std::vector<double> cancellation_samples;
  if (!run_full_scan_samples(source, indexed.document_revision,
                             indexed.source_size_bytes, samples,
                             &full_scan_samples) ||
      !run_cancellation_samples(source, indexed.document_revision,
                                indexed.source_size_bytes, samples,
                                &cancellation_samples))
    return false;
  report_distribution("search-full-scan", full_scan_samples);
  report_distribution("search-cancel-latency", cancellation_samples);
  report_memory("search-complete");
  source.stop();
  report_large_document_memory_profile("search-source-after-index",
                                       source.memory_profile());
  return true;
}

}  // namespace plainroot::editor::prototype
