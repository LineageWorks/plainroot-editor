#include "large_document_session_prototype.hpp"

namespace plainroot::editor::prototype {

LargeDocumentMemoryProfile LargeDocumentSession::memory_profile() const {
  LargeDocumentMemoryProfile profile = source_.memory_profile();
  profile.path_string_capacity_bytes += source_path_.capacity();
  profile.viewport_line_storage_capacity_bytes =
      lines_.capacity() * sizeof(ViewLine);
  for (const auto &line : lines_) {
    profile.viewport_bidi_run_capacity_bytes +=
        line.source_bidi_visual_runs.capacity() *
        sizeof(plainroot_render_text_bidi_source_visual_run_v1);
    profile.viewport_bidi_navigation_capacity_bytes +=
        line.source_bidi_navigation_runs.capacity() *
        sizeof(SourceBidiNavigationRun);
    profile.viewport_line_text_capacity_bytes += line.utf8.capacity();
    profile.viewport_shaping_context_capacity_bytes +=
        line.shaping_context_utf8.capacity();
  }
  profile.viewport_text_capacity_bytes = viewport_text_.capacity();
  profile.pending_edit_text_capacity_bytes =
      pending_edit_view_text_.capacity() + deferred_edit_view_text_.capacity();
  return profile;
}

bool LargeDocumentSession::try_memory_profile(
    LargeDocumentMemoryProfile *profile) const {
  if (profile == nullptr) return false;
  LargeDocumentMemoryProfile snapshot;
  if (!source_.try_memory_profile(&snapshot)) return false;
  snapshot.path_string_capacity_bytes += source_path_.capacity();
  snapshot.viewport_line_storage_capacity_bytes =
      lines_.capacity() * sizeof(ViewLine);
  for (const auto &line : lines_) {
    snapshot.viewport_bidi_run_capacity_bytes +=
        line.source_bidi_visual_runs.capacity() *
        sizeof(plainroot_render_text_bidi_source_visual_run_v1);
    snapshot.viewport_bidi_navigation_capacity_bytes +=
        line.source_bidi_navigation_runs.capacity() *
        sizeof(SourceBidiNavigationRun);
    snapshot.viewport_line_text_capacity_bytes += line.utf8.capacity();
    snapshot.viewport_shaping_context_capacity_bytes +=
        line.shaping_context_utf8.capacity();
  }
  snapshot.viewport_text_capacity_bytes = viewport_text_.capacity();
  snapshot.pending_edit_text_capacity_bytes =
      pending_edit_view_text_.capacity() + deferred_edit_view_text_.capacity();
  *profile = snapshot;
  return true;
}

}  // namespace plainroot::editor::prototype
