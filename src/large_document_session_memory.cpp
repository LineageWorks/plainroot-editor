#include "large_document_session_prototype.hpp"

namespace plainroot::editor::prototype {

LargeDocumentMemoryProfile LargeDocumentSession::memory_profile() const {
  LargeDocumentMemoryProfile profile = source_.memory_profile();
  profile.path_string_capacity_bytes += source_path_.capacity();
  profile.viewport_line_storage_capacity_bytes =
      lines_.capacity() * sizeof(ViewLine);
  for (const auto &line : lines_) {
    profile.viewport_line_text_capacity_bytes += line.utf8.capacity();
    profile.viewport_shaping_context_capacity_bytes +=
        line.shaping_context_utf8.capacity();
  }
  profile.viewport_text_capacity_bytes = viewport_text_.capacity();
  profile.pending_edit_text_capacity_bytes =
      pending_edit_view_text_.capacity() + deferred_edit_view_text_.capacity();
  return profile;
}

}  // namespace plainroot::editor::prototype
