#include "large_document_profile.hpp"
#include "large_document_session_prototype.hpp"

#include <cstdio>

namespace plainroot::editor::prototype {

LargeDocumentMemoryProfile LargeDocumentSession::memory_profile() const {
  return complete_memory_profile(source_.memory_profile());
}

LargeDocumentMemoryProfile LargeDocumentSession::complete_memory_profile(
    LargeDocumentMemoryProfile profile) const {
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
  if (profile == nullptr)
    return false;
  LargeDocumentMemoryProfile snapshot;
  if (!source_.try_memory_profile(&snapshot))
    return false;
  *profile = complete_memory_profile(snapshot);
  return true;
}

void LargeDocumentSession::capture_memory_profile(
    std::string_view stage, const LargeDocumentMemoryProfile *source_snapshot) {
  if (!large_document_profile_enabled())
    return;
  if (source_snapshot != nullptr) {
    log_large_document_memory_profile(
        stage, complete_memory_profile(*source_snapshot));
    return;
  }
  LargeDocumentMemoryProfile profile;
  if (try_memory_profile(&profile)) {
    log_large_document_memory_profile(stage, profile);
    return;
  }
  std::fprintf(stderr,
               "plainroot-editor-large-profile "
               "op=memory-snapshot-deferred stage=%.*s "
               "reason=source-snapshot-unavailable\n",
               static_cast<int>(stage.size()), stage.data());
}

} // namespace plainroot::editor::prototype
