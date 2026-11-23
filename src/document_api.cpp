#include <plainroot/editor/document.h>

#include "document.hpp"

#include <algorithm>
#include <new>

struct plainroot_editor_document {
  plainroot::editor::Document model;
};

plainroot_editor_document *plainroot_editor_document_create_v1() {
  try { return new plainroot_editor_document; } catch (...) { return nullptr; }
}

void plainroot_editor_document_release_v1(plainroot_editor_document *document) {
  delete document;
}

plainroot_core_fs_result_v1 plainroot_editor_document_open_v1(
    plainroot_editor_document *document, const char *path, uint64_t maximum_bytes) {
  if (!document || !path || !maximum_bytes) return PLAINROOT_CORE_FS_INVALID_ARGUMENT;
  try { return document->model.open(path, nullptr, std::min(
      maximum_bytes, uint64_t{plainroot::editor::Document::kMaximumFileBytes})); }
  catch (const std::bad_alloc&) { return PLAINROOT_CORE_FS_OUT_OF_MEMORY; }
  catch (...) { return PLAINROOT_CORE_FS_IO_ERROR; }
}

plainroot_core_fs_result_v1 plainroot_editor_document_save_v1(
    plainroot_editor_document *document) {
  if (!document || !document->model.has_path())
    return PLAINROOT_CORE_FS_INVALID_ARGUMENT;
  return document->model.save(document->model.path(), false);
}

const char *plainroot_editor_document_path_v1(const plainroot_editor_document *document) {
  return document ? document->model.path().c_str() : nullptr;
}

const char *plainroot_editor_document_text_v1(const plainroot_editor_document *document, size_t *size) {
  if (size) *size = document ? document->model.text().size() : 0;
  return document ? document->model.text().data() : nullptr;
}

int plainroot_editor_document_dirty_v1(const plainroot_editor_document *document) {
  return document && document->model.dirty();
}

int plainroot_editor_document_edit_v1(plainroot_editor_document *document, const char *text, size_t size, size_t anchor, size_t cursor) {
  return document && text && size <= plainroot::editor::Document::kMaximumFileBytes &&
         document->model.accept_widget_edit({text, size}, {anchor, cursor});
}

void plainroot_editor_document_selection_v1(plainroot_editor_document *document, size_t anchor, size_t cursor) {
  if (document) document->model.set_selection({anchor, cursor});
}

int plainroot_editor_document_history_v1(plainroot_editor_document *document, int redo, size_t *anchor, size_t *cursor) {
  if (!document || !anchor || !cursor) return 0;
  plainroot::editor::Selection selection;
  const bool changed = redo ? document->model.redo(&selection)
                            : document->model.undo(&selection);
  if (changed) {
    *anchor = selection.anchor;
    *cursor = selection.cursor;
  }
  return changed;
}
