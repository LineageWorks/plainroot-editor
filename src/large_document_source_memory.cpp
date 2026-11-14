#include "large_document_source_prototype.hpp"

#include "large_document_piece_table_prototype.hpp"

namespace plainroot::editor::prototype {

LargeDocumentMemoryProfile LargeDocumentSource::memory_profile() const {
  std::lock_guard state_lock(document_state_mutex_);
  LargeDocumentMemoryProfile profile;
  profile.path_string_capacity_bytes = path_.capacity() + saved_path_.capacity();
  profile.sparse_index_capacity_bytes = index_storage_bytes();
  profile.bidi_analysis_capacity_bytes = bidi_cache_capacity_bytes_;
  profile.bidi_visual_index_capacity_bytes =
      bidi_cache_visual_index_capacity_bytes_;
  if (editable_ != nullptr) {
    const LargeDocumentMemoryProfile table_profile = editable_->memory_profile();
    profile.inserted_text_capacity_bytes =
        table_profile.inserted_text_capacity_bytes;
    profile.piece_descriptor_capacity_bytes =
        table_profile.piece_descriptor_capacity_bytes;
    profile.history_capacity_bytes = table_profile.history_capacity_bytes;
  }
  return profile;
}

bool LargeDocumentSource::try_memory_profile(
    LargeDocumentMemoryProfile *profile) const {
  if (profile == nullptr) return false;
  std::unique_lock state_lock(document_state_mutex_, std::try_to_lock);
  if (!state_lock.owns_lock()) return false;

  LargeDocumentMemoryProfile snapshot;
  snapshot.path_string_capacity_bytes = path_.capacity() + saved_path_.capacity();
  snapshot.sparse_index_capacity_bytes = index_storage_bytes();
  snapshot.bidi_analysis_capacity_bytes = bidi_cache_capacity_bytes_;
  snapshot.bidi_visual_index_capacity_bytes =
      bidi_cache_visual_index_capacity_bytes_;
  if (editable_ != nullptr) {
    const LargeDocumentMemoryProfile table_profile = editable_->memory_profile();
    snapshot.inserted_text_capacity_bytes =
        table_profile.inserted_text_capacity_bytes;
    snapshot.piece_descriptor_capacity_bytes =
        table_profile.piece_descriptor_capacity_bytes;
    snapshot.history_capacity_bytes = table_profile.history_capacity_bytes;
  }
  *profile = snapshot;
  return true;
}

}  // namespace plainroot::editor::prototype
