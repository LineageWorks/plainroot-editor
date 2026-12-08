/**
 * @file
 * @brief Owned editable UTF-8 document, file persistence, selection, and undo history.
 *
 * Confine each document handle to one thread at a time. Text and path views
 * expire at the next mutation or release. Selection offsets are UTF-8 bytes.
 */

#ifndef PLAINROOT_EDITOR_DOCUMENT_H
#define PLAINROOT_EDITOR_DOCUMENT_H

#include <plainroot/core/filesystem.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PLAINROOT_EDITOR_DOCUMENT_API __attribute__((visibility("default")))

typedef struct plainroot_editor_document plainroot_editor_document;

/** Create an empty document, or return NULL if allocation fails.
 * @see plainroot_editor_document_release_v1()
 */
PLAINROOT_EDITOR_DOCUMENT_API plainroot_editor_document *plainroot_editor_document_create_v1(void);
/** Release an owned document and invalidate its borrowed views. */
PLAINROOT_EDITOR_DOCUMENT_API void plainroot_editor_document_release_v1(plainroot_editor_document *document);
/** Open a document using the smaller of the positive byte limit and the
 * ordinary document model's maximum file size. */
PLAINROOT_EDITOR_DOCUMENT_API plainroot_core_fs_result_v1 plainroot_editor_document_open_v1(plainroot_editor_document *document, const char *path, uint64_t maximum_bytes);
/** Save to the current path. A document without a path returns INVALID_ARGUMENT. */
PLAINROOT_EDITOR_DOCUMENT_API plainroot_core_fs_result_v1 plainroot_editor_document_save_v1(plainroot_editor_document *document);
/** Return the borrowed path, or NULL if the document handle is NULL. */
PLAINROOT_EDITOR_DOCUMENT_API const char *plainroot_editor_document_path_v1(const plainroot_editor_document *document);
/** Borrow the UTF-8 text and optionally return its length in bytes. */
PLAINROOT_EDITOR_DOCUMENT_API const char *plainroot_editor_document_text_v1(const plainroot_editor_document *document, size_t *size);
/** Return whether the current text has unsaved changes. */
PLAINROOT_EDITOR_DOCUMENT_API int plainroot_editor_document_dirty_v1(const plainroot_editor_document *document);
/** Apply a widget edit from the complete UTF-8 text and its selection.
 * Supply `size`, `anchor`, and `cursor` in bytes. */
PLAINROOT_EDITOR_DOCUMENT_API int plainroot_editor_document_edit_v1(plainroot_editor_document *document, const char *text, size_t size, size_t anchor, size_t cursor);
/** Change the selection using UTF-8 byte offsets without editing text. */
PLAINROOT_EDITOR_DOCUMENT_API void plainroot_editor_document_selection_v1(plainroot_editor_document *document, size_t anchor, size_t cursor);
/** Undo or redo one edit. On success, write the restored selection to the two
 * required output pointers and return 1. When no edit is applied, return 0
 * and leave both outputs untouched. */
PLAINROOT_EDITOR_DOCUMENT_API int plainroot_editor_document_history_v1(plainroot_editor_document *document, int redo, size_t *anchor, size_t *cursor);

#ifdef __cplusplus
}
#endif
#endif
