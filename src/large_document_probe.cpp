#include "large_document_history_prototype.hpp"
#include "large_document_benchmark.hpp"
#include "large_document_edit_demo.hpp"
#include "large_document_source_prototype.hpp"

#include <charconv>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

using namespace plainroot::editor::prototype;

bool parse_u64(std::string_view text, std::uint64_t *value) {
  if (value == nullptr || text.empty())
    return false;
  const char *begin = text.data();
  const char *end = begin + text.size();
  const auto parsed = std::from_chars(begin, end, *value);
  return parsed.ec == std::errc{} && parsed.ptr == end;
}

const char *request_status_name(RequestStatus status) {
  switch (status) {
  case RequestStatus::queued:
    return "queued";
  case RequestStatus::invalid_argument:
    return "invalid-argument";
  case RequestStatus::queue_full:
    return "queue-full";
  case RequestStatus::out_of_memory:
    return "out-of-memory";
  case RequestStatus::io_error:
    return "io-error";
  case RequestStatus::stopped:
    return "stopped";
  case RequestStatus::source_failed:
    return "source-failed";
  case RequestStatus::index_pending:
    return "index-pending";
  }
  return "unknown";
}

const char *history_result_name(HistoryRecordResult result) {
  switch (result) {
  case HistoryRecordResult::recorded:
    return "recorded";
  case HistoryRecordResult::not_undoable:
    return "history-barrier";
  case HistoryRecordResult::out_of_memory:
    return "out-of-memory";
  }
  return "unknown";
}

bool run_history_demo(std::size_t byte_budget) {
  BoundedEditHistory history(byte_budget);
  constexpr std::size_t kEditSizes[] = {64, 96, 48, 160};
  std::cout << "history budget=" << history.byte_budget() << " bytes\n";

  constexpr std::size_t kEditCount = sizeof(kEditSizes) / sizeof(kEditSizes[0]);
  for (std::size_t index = 0; index < kEditCount; ++index) {
    EditDelta edit;
    edit.byte_offset = index * 4096;
    try {
      edit.removed.resize(kEditSizes[index] / 3);
      edit.inserted.resize(kEditSizes[index] - edit.removed.size());
    } catch (...) {
      std::cerr << "could not allocate history demonstration payload\n";
      return false;
    }
    const auto result = history.record(std::move(edit));
    std::cout << "  edit " << index + 1 << ": " << history_result_name(result)
              << ", accounted=" << history.accounted_bytes()
              << ", undo=" << history.undo_count()
              << ", redo=" << history.redo_count() << '\n';
  }

  const EditDelta *delta = nullptr;
  if (history.undo(&delta)) {
    std::cout << "  undo: offset=" << delta->byte_offset
              << ", removed=" << delta->removed.size()
              << ", inserted=" << delta->inserted.size()
              << ", accounted=" << history.accounted_bytes() << '\n';
  }
  if (history.redo(&delta)) {
    std::cout << "  redo: offset=" << delta->byte_offset
              << ", removed=" << delta->removed.size()
              << ", inserted=" << delta->inserted.size()
              << ", accounted=" << history.accounted_bytes() << '\n';
  }
  return true;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::cerr << "usage: " << argv[0] << " FILE [FIRST_LINE [COUNT]]\n"
              << "  [--history-demo BYTES] [--edit-demo] [--benchmark]\n"
              << "  [--search-benchmark SAMPLES] [--save-benchmark OUTPUT]\n";
    return 2;
  }

  std::uint64_t first_line = 1;
  std::uint64_t parsed_count = 8;
  bool have_first_line = false;
  bool have_count = false;
  bool have_history_budget = false;
  bool have_edit_demo = false;
  bool have_benchmark = false;
  bool have_search_benchmark = false;
  bool have_save_benchmark = false;
  std::uint64_t search_samples = 0;
  std::string_view save_target;
  std::uint64_t history_budget = 0;
  for (int index = 2; index < argc; ++index) {
    const std::string_view argument(argv[index]);
    if (argument == "--history-demo") {
      if (++index >= argc || !parse_u64(argv[index], &history_budget) ||
          history_budget > static_cast<std::uint64_t>(
                               std::numeric_limits<std::size_t>::max())) {
        std::cerr << "--history-demo requires a valid byte budget\n";
        return 2;
      }
      have_history_budget = true;
    } else if (argument == "--edit-demo") {
      have_edit_demo = true;
    } else if (argument == "--benchmark") {
      have_benchmark = true;
    } else if (argument == "--search-benchmark") {
      if (++index >= argc || !parse_u64(argv[index], &search_samples) ||
          search_samples == 0 || search_samples > 1000) {
        std::cerr << "--search-benchmark requires a sample count from 1 to "
                     "1000\n";
        return 2;
      }
      have_search_benchmark = true;
    } else if (argument == "--save-benchmark") {
      if (++index >= argc || argv[index][0] == '\0') {
        std::cerr << "--save-benchmark requires an output path\n";
        return 2;
      }
      save_target = argv[index];
      have_save_benchmark = true;
    } else {
      std::uint64_t value = 0;
      if (!parse_u64(argument, &value)) {
        std::cerr << "invalid numeric argument: " << argument << '\n';
        return 2;
      }
      if (!have_first_line) {
        first_line = value;
        have_first_line = true;
      } else if (!have_count) {
        parsed_count = value;
        have_count = true;
      } else {
        std::cerr << "unexpected argument: " << argument << '\n';
        return 2;
      }
    }
  }
  if (parsed_count > LargeDocumentSource::kMaximumRequestLines) {
    std::cerr << "COUNT must be at most "
              << LargeDocumentSource::kMaximumRequestLines << '\n';
    return 2;
  }
  if (parsed_count == 0) {
    std::cerr << "COUNT must be greater than zero\n";
    return 2;
  }

  if (have_benchmark) {
    if (have_first_line || have_count || have_history_budget || have_edit_demo ||
        have_search_benchmark || have_save_benchmark) {
      std::cerr << "--benchmark cannot be combined with other probe options\n";
      return 2;
    }
    return run_large_document_benchmark(argv[1]) ? 0 : 1;
  }
  if (have_search_benchmark) {
    if (have_first_line || have_count || have_history_budget || have_edit_demo ||
        have_save_benchmark) {
      std::cerr << "--search-benchmark cannot be combined with other probe "
                   "options\n";
      return 2;
    }
    return run_large_document_search_benchmark(
               argv[1], static_cast<std::uint32_t>(search_samples))
               ? 0
               : 1;
  }
  if (have_save_benchmark) {
    if (have_first_line || have_count || have_history_budget ||
        have_edit_demo) {
      std::cerr << "--save-benchmark cannot be combined with other probe "
                   "options\n";
      return 2;
    }
    return run_large_document_save_benchmark(argv[1], save_target) ? 0 : 1;
  }

  LargeDocumentSource source(argv[1]);
  if (!source.start()) {
    std::cerr << "could not start source worker\n";
    return 1;
  }

  std::uint64_t request_id = 0;
  auto request_started = std::chrono::steady_clock::now();
  const auto accepted = source.request_lines(
      first_line, static_cast<std::uint32_t>(parsed_count), 1, &request_id);
  if (accepted != RequestStatus::queued) {
    std::cerr << "viewport request rejected: " << request_status_name(accepted)
              << '\n';
    return 1;
  }

  std::uint64_t next_line = first_line;
  std::uint64_t remaining = parsed_count;
  SourceError final_error = SourceError::none;
  while (remaining > 0) {
    if (!source.wait_for_completion(std::chrono::seconds(30))) {
      const SourceProgress current = source.progress();
      std::cerr << (current.failed ? "viewport request failed; scanned="
                                   : "viewport request timed out; scanned=")
                << current.bytes_scanned
                << " bytes, known lines=" << current.known_line_starts;
      if (current.failed)
        std::cerr << ", source error=" << source_error_name(current.error);
      std::cerr << '\n';
      return 1;
    }

    ViewCompletion completion;
    if (!source.take_completion(&completion))
      continue;
    const auto response_time =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - request_started);
    std::cout << "viewport request=" << completion.request_id
              << " revision=" << completion.document_revision
              << " first-line=" << completion.first_line
              << " elapsed-us=" << response_time.count()
              << " known-lines=" << completion.known_line_starts
              << " exact=" << (completion.line_count_exact ? "yes" : "no")
              << " range-complete="
              << (completion.range_complete ? "yes" : "no")
              << " result=" << source_error_name(completion.error) << '\n';
    for (const auto &line : completion.lines) {
      std::cout << "  line=" << line.line_number
                << " document-byte-offset=" << line.document_byte_offset
                << " utf8-bytes=" << line.byte_length
                << " oversized=" << (line.oversized ? "yes" : "no")
                << (line.oversized ? " (metadata only)" : "") << '\n';
    }

    if (completion.error != SourceError::none) {
      final_error = completion.error;
      break;
    }
    if (completion.lines.empty())
      break;
    remaining -= completion.lines.size();
    next_line += completion.lines.size();
    if (remaining == 0 || completion.range_complete)
      break;

    SourceProgress indexed_progress = source.progress();
    if (!indexed_progress.index_complete && !indexed_progress.failed) {
      if (!source.wait_for_index(std::chrono::seconds(30))) {
        std::cerr << "timed out waiting for the line index\n";
        return 1;
      }
      indexed_progress = source.progress();
    }
    if (indexed_progress.failed) {
      final_error = indexed_progress.error;
      break;
    }
    if (indexed_progress.line_count_exact &&
        next_line > indexed_progress.known_line_starts)
      break;

    request_started = std::chrono::steady_clock::now();
    const auto status = source.request_lines(
        next_line, static_cast<std::uint32_t>(remaining), 1, &request_id);
    if (status != RequestStatus::queued) {
      std::cerr << "follow-up viewport request rejected: "
                << request_status_name(status) << '\n';
      return 1;
    }
  }

  const bool index_finished = source.wait_for_index(std::chrono::seconds(30));
  const SourceProgress final_progress = source.progress();
  std::cout << "index finished=" << (index_finished ? "yes" : "no")
            << " scanned=" << final_progress.bytes_scanned << '/';
  if (final_progress.size_known)
    std::cout << final_progress.source_size_bytes;
  else
    std::cout << "unknown";
  std::cout << " bytes, known-lines=" << final_progress.known_line_starts
            << " exact=" << (final_progress.line_count_exact ? "yes" : "no")
            << " index-complete="
            << (final_progress.index_complete ? "yes" : "no")
            << " oversized-lines=" << final_progress.oversized_line_count
            << " sparse-index-bytes=" << final_progress.sparse_index_bytes;
  if (final_progress.failed)
    std::cout << " error=" << source_error_name(final_progress.error);
  std::cout << '\n';

  if (have_edit_demo && !run_edit_demo(source, 1))
    return 1;

  if (have_history_budget &&
      !run_history_demo(static_cast<std::size_t>(history_budget)))
    return 1;

  return final_error == SourceError::none && !final_progress.failed ? 0 : 1;
}
