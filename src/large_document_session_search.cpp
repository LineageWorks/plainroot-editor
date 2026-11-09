#include "large_document_session_prototype.hpp"

namespace plainroot::editor::prototype {

RequestStatus LargeDocumentSession::find_next(
    std::string_view needle, std::size_t from_view_offset) {
  if (pending_find_id_ != 0 || pending_find_view_ ||
      pending_operation_id_ != 0 || pending_view_id_ != 0 ||
      pending_save_id_ != 0)
    return RequestStatus::queue_full;
  std::uint64_t document_offset = 0;
  if (!map_view_offset(from_view_offset, &document_offset))
    return RequestStatus::invalid_argument;
  const std::uint64_t document_line = line_for_view_offset(from_view_offset);
  if (document_line == 0) return RequestStatus::invalid_argument;

  std::uint64_t request_id = 0;
  const RequestStatus result = source_.request_find_next(
      needle, document_offset, document_line, revision_, &request_id);
  if (result == RequestStatus::queued) {
    pending_find_id_ = request_id;
    pending_document_selection_valid_ = false;
  }
  return result;
}

RequestStatus LargeDocumentSession::replace_all(
    std::string_view needle, std::string_view replacement) {
  if (pending_find_id_ != 0 || pending_find_view_ ||
      pending_operation_id_ != 0 || pending_view_id_ != 0 ||
      pending_save_id_ != 0 || pending_stream_id_ != 0)
    return RequestStatus::queue_full;

  std::uint64_t request_id = 0;
  const RequestStatus result = source_.request_replace_all(
      needle, replacement, revision_, 1, kViewportLines, &request_id);
  if (result == RequestStatus::queued) {
    pending_operation_id_ = request_id;
    pending_find_id_ = request_id;
    pending_replace_all_ = true;
    pending_document_range_edit_ = false;
    pending_document_selection_valid_ = false;
  }
  return result;
}

bool LargeDocumentSession::cancel_find_next() {
  return pending_find_id_ != 0 &&
         source_.cancel_find_next(pending_find_id_);
}

}  // namespace plainroot::editor::prototype
