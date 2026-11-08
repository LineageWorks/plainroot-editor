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
                   candidate.kind == Request::Kind::find_next;
          });
      if (request == requests_.end()) return false;

      ViewCompletion completion;
      completion.kind = CompletionKind::find_next;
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
