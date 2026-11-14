#include "large_document_profile.hpp"

#include "large_document_source_prototype.hpp"

#include <cstdio>

namespace plainroot::editor::prototype {

void log_large_document_memory_profile(
    std::string_view stage, const LargeDocumentMemoryProfile &profile) {
  std::fprintf(
      stderr,
      "plainroot-editor-large-profile op=retained-memory stage=%.*s "
      "total_capacity_bytes=%zu path_string_capacity_bytes=%zu "
      "sparse_index_capacity_bytes=%zu bidi_analysis_capacity_bytes=%zu "
      "bidi_visual_index_capacity_bytes=%zu "
      "inserted_text_capacity_bytes=%zu "
      "piece_descriptor_capacity_bytes=%zu history_capacity_bytes=%zu "
      "viewport_line_storage_capacity_bytes=%zu "
      "viewport_bidi_run_capacity_bytes=%zu "
      "viewport_bidi_navigation_capacity_bytes=%zu "
      "viewport_line_text_capacity_bytes=%zu "
      "viewport_shaping_context_capacity_bytes=%zu "
      "viewport_text_capacity_bytes=%zu "
      "pending_edit_text_capacity_bytes=%zu\n",
      static_cast<int>(stage.size()), stage.data(),
      profile.total_capacity_bytes(), profile.path_string_capacity_bytes,
      profile.sparse_index_capacity_bytes, profile.bidi_analysis_capacity_bytes,
      profile.bidi_visual_index_capacity_bytes,
      profile.inserted_text_capacity_bytes,
      profile.piece_descriptor_capacity_bytes, profile.history_capacity_bytes,
      profile.viewport_line_storage_capacity_bytes,
      profile.viewport_bidi_run_capacity_bytes,
      profile.viewport_bidi_navigation_capacity_bytes,
      profile.viewport_line_text_capacity_bytes,
      profile.viewport_shaping_context_capacity_bytes,
      profile.viewport_text_capacity_bytes,
      profile.pending_edit_text_capacity_bytes);
}

}  // namespace plainroot::editor::prototype
