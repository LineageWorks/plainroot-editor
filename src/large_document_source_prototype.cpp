#include "large_document_source_prototype.hpp"
#include "large_document_source_internal.hpp"

#include <limits>
#include <utility>

namespace plainroot::editor::prototype {
using detail::add_would_overflow;
using detail::kMaximumOutstandingRequests;

LargeDocumentSource::LargeDocumentSource(std::string path)
    : path_(std::move(path)) {}

LargeDocumentSource::~LargeDocumentSource() { stop(); }

bool LargeDocumentSource::start() {
  std::lock_guard lock(mutex_);
  if (started_ || path_.empty())
    return false;
  started_ = true;
  try {
    worker_ = std::thread(&LargeDocumentSource::worker_main, this);
    return true;
  } catch (...) {
    started_ = false;
    worker_done_ = true;
    progress_.failed = true;
    progress_.error = SourceError::io_error;
    condition_.notify_all();
    return false;
  }
}

RequestStatus LargeDocumentSource::request_lines(
    std::uint64_t first_line, std::uint32_t line_count,
    std::uint64_t document_revision, std::uint64_t *request_id) {
  if (request_id != nullptr)
    *request_id = 0;
  if (request_id == nullptr || first_line == 0 || line_count == 0 ||
      line_count > kMaximumRequestLines ||
      add_would_overflow(first_line, line_count - 1))
    return RequestStatus::invalid_argument;

  std::lock_guard lock(mutex_);
  if (!started_ || stop_requested_)
    return RequestStatus::stopped;
  if (worker_done_ || progress_.failed)
    return RequestStatus::source_failed;
  if (outstanding_requests_ >= kMaximumOutstandingRequests)
    return RequestStatus::queue_full;

  if (next_request_id_ == std::numeric_limits<std::uint64_t>::max())
    return RequestStatus::invalid_argument;
  const std::uint64_t id = next_request_id_;
  try {
    requests_.push_back({id, document_revision, first_line, line_count});
  } catch (...) {
    return RequestStatus::out_of_memory;
  }
  ++next_request_id_;
  ++outstanding_requests_;
  *request_id = id;
  condition_.notify_all();
  return RequestStatus::queued;
}

bool LargeDocumentSource::take_completion(ViewCompletion *completion) {
  if (completion == nullptr)
    return false;
  std::lock_guard lock(mutex_);
  if (completions_.empty())
    return false;
  *completion = std::move(completions_.front());
  completions_.pop_front();
  if (outstanding_requests_ > 0)
    --outstanding_requests_;
  condition_.notify_all();
  return true;
}

bool LargeDocumentSource::wait_for_completion(
    std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex_);
  condition_.wait_for(lock, timeout, [this] {
    return !completions_.empty() || worker_done_ || stop_requested_;
  });
  return !completions_.empty();
}

bool LargeDocumentSource::wait_for_index(std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex_);
  condition_.wait_for(lock, timeout, [this] {
    return progress_.line_count_exact || progress_.failed || stop_requested_;
  });
  return progress_.line_count_exact || progress_.failed;
}

SourceProgress LargeDocumentSource::progress() const {
  std::lock_guard lock(mutex_);
  return progress_;
}

void LargeDocumentSource::stop() {
  {
    std::lock_guard lock(mutex_);
    if (!started_)
      return;
    stop_requested_ = true;
    requests_.clear();
    completions_.clear();
    outstanding_requests_ = 0;
  }
  condition_.notify_all();
  if (worker_.joinable())
    worker_.join();
  std::lock_guard lock(mutex_);
  worker_done_ = true;
}

void LargeDocumentSource::worker_main() {
  if (!open_source())
    return;

  while (true) {
    Request request;
    bool have_request = false;
    bool should_scan = false;
    {
      std::unique_lock lock(mutex_);
      condition_.wait(lock, [this] {
        return stop_requested_ || worker_done_ || !requests_.empty() ||
               (!progress_.line_count_exact && !progress_.failed);
      });
      if (stop_requested_ || worker_done_)
        break;

      if (!requests_.empty() &&
          (requests_.front().first_line <= progress_.known_line_starts ||
           progress_.line_count_exact)) {
        request = requests_.front();
        requests_.pop_front();
        have_request = true;
      } else if (!progress_.line_count_exact) {
        should_scan = true;
      }
    }

    if (have_request) {
      ViewCompletion completion;
      completion.request_id = request.request_id;
      completion.document_revision = request.document_revision;
      completion.first_line = request.first_line;
      try {
        completion.error = read_view(request, &completion);
      } catch (...) {
        completion.lines.clear();
        completion.error = SourceError::out_of_memory;
      }
      std::int32_t native_error = 0;
      if (!seek_absolute(scan_offset_, &native_error)) {
        completion.error = SourceError::io_error;
        completion.native_error = native_error;
        completion.lines.clear();
        complete_request(std::move(completion));
        publish_failure(SourceError::io_error, native_error);
        return;
      }
      complete_request(std::move(completion));
    } else if (should_scan && !scan_chunk()) {
      return;
    }
  }

  std::lock_guard lock(mutex_);
  worker_done_ = true;
  condition_.notify_all();
}

void LargeDocumentSource::publish_failure(SourceError error,
                                          std::int32_t native_error) {
  scan_failed_ = true;
  {
    std::lock_guard lock(mutex_);
    progress_.failed = true;
    progress_.error = error;
    progress_.native_error = native_error;
    progress_.bytes_scanned = scan_offset_;
    progress_.known_line_starts = next_line_number_;
    progress_.sparse_index_bytes = anchors_.capacity() * sizeof(Anchor);
    worker_done_ = true;
    while (!requests_.empty()) {
      const Request request = requests_.front();
      requests_.pop_front();
      ViewCompletion completion;
      completion.request_id = request.request_id;
      completion.document_revision = request.document_revision;
      completion.first_line = request.first_line;
      completion.error = error;
      completion.native_error = native_error;
      try {
        completions_.push_back(std::move(completion));
      } catch (...) {
        if (outstanding_requests_ > 0)
          --outstanding_requests_;
      }
    }
  }
  condition_.notify_all();
}

void LargeDocumentSource::complete_request(ViewCompletion completion) {
  std::lock_guard lock(mutex_);
  if (stop_requested_)
    return;
  try {
    completions_.push_back(std::move(completion));
  } catch (...) {
    progress_.failed = true;
    progress_.error = SourceError::out_of_memory;
    worker_done_ = true;
    if (outstanding_requests_ > 0)
      --outstanding_requests_;
    while (!requests_.empty()) {
      requests_.pop_front();
      if (outstanding_requests_ > 0)
        --outstanding_requests_;
    }
  }
  condition_.notify_all();
}

const char *source_error_name(SourceError error) {
  switch (error) {
  case SourceError::none:
    return "none";
  case SourceError::open_failed:
    return "open-failed";
  case SourceError::io_error:
    return "io-error";
  case SourceError::invalid_text:
    return "invalid-text";
  case SourceError::line_too_large:
    return "line-too-large";
  case SourceError::result_too_large:
    return "result-too-large";
  case SourceError::out_of_memory:
    return "out-of-memory";
  case SourceError::out_of_range:
    return "out-of-range";
  case SourceError::index_budget_exceeded:
    return "index-budget-exceeded";
  }
  return "unknown";
}

} // namespace plainroot::editor::prototype
