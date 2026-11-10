#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <utility>

namespace plainroot::editor::prototype {

bool LargeDocumentSource::cancel_find_next(std::uint64_t request_id) {
  if (request_id == 0) return false;

  {
    std::lock_guard lock(mutex_);
    if (active_find_request_id_ == request_id) {
      cancel_active_find_ = true;
    } else {
      const auto request = std::find_if(
          requests_.begin(), requests_.end(),
          [request_id](const Request &candidate) {
            return candidate.request_id == request_id &&
                   (candidate.kind == Request::Kind::find_next ||
                    candidate.kind == Request::Kind::replace_all);
          });
      if (request == requests_.end()) return false;

      ViewCompletion completion;
      completion.kind = request->kind == Request::Kind::find_next
                            ? CompletionKind::find_next
                            : CompletionKind::edit;
      completion.request_id = request->request_id;
      completion.document_revision = request->document_revision;
      completion.error = SourceError::cancelled;
      completion.edit.result = EditResult::io_error;
      completion.edit.document_revision = request->document_revision;
      try {
        completions_.push_back(std::move(completion));
      } catch (...) {
        return false;
      }
      requests_.erase(request);
    }
  }

  condition_.notify_all();
  notify_wakeup();
  return true;
}

bool LargeDocumentSource::cancel_stream(std::uint64_t request_id) {
  if (request_id == 0) return false;

  {
    std::lock_guard lock(mutex_);
    if (active_stream_request_id_ == request_id &&
        active_stream_sink_ != nullptr) {
      active_stream_sink_->cancelled.store(true, std::memory_order_release);
    } else {
      const auto request = std::find_if(
          requests_.begin(), requests_.end(),
          [request_id](const Request &candidate) {
            return candidate.request_id == request_id &&
                   candidate.kind == Request::Kind::stream_range;
          });
      if (request == requests_.end()) return false;

      ViewCompletion completion;
      completion.kind = CompletionKind::stream_range;
      completion.request_id = request->request_id;
      completion.document_revision = request->document_revision;
      completion.error = SourceError::cancelled;
      try {
        completions_.push_back(std::move(completion));
      } catch (...) {
        return false;
      }
      requests_.erase(request);
    }
  }

  condition_.notify_all();
  notify_wakeup();
  return true;
}

}  // namespace plainroot::editor::prototype
