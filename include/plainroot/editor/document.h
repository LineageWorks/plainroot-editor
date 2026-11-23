#ifndef PLAINROOT_EDITOR_DOCUMENT_H
#define PLAINROOT_EDITOR_DOCUMENT_H

#include <plainroot/core/filesystem.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PLAINROOT_EDITOR_DOCUMENT_API __attribute__((visibility("default")))

typedef struct plainroot_editor_document plainroot_editor_document;

/* The caller owns the document. Confine each handle to one thread at a time.
 * Text and path views are borrowed until the next mutation or release. */
PLAINROOT_EDITOR_DOCUMENT_API plainroot_editor_document *plainroot_editor_document_create_v1(void);
PLAINROOT_EDITOR_DOCUMENT_API void plainroot_editor_document_release_v1(plainroot_editor_document *document);
/* Bound the read before decoding. The limit must be positive. */
PLAINROOT_EDITOR_DOCUMENT_API plainroot_core_fs_result_v1 plainroot_editor_document_open_v1(plainroot_editor_document *document, const char *path, uint64_t maximum_bytes);
PLAINROOT_EDITOR_DOCUMENT_API plainroot_core_fs_result_v1 plainroot_editor_document_save_v1(plainroot_editor_document *document);
PLAINROOT_EDITOR_DOCUMENT_API const char *plainroot_editor_document_path_v1(const plainroot_editor_document *document);
PLAINROOT_EDITOR_DOCUMENT_API const char *plainroot_editor_document_text_v1(const plainroot_editor_document *document, size_t *size);
PLAINROOT_EDITOR_DOCUMENT_API int plainroot_editor_document_dirty_v1(const plainroot_editor_document *document);
/* Supply valid UTF-8 and a selection in UTF-8 byte offsets. */
PLAINROOT_EDITOR_DOCUMENT_API int plainroot_editor_document_edit_v1(plainroot_editor_document *document, const char *text, size_t size, size_t anchor, size_t cursor);
PLAINROOT_EDITOR_DOCUMENT_API void plainroot_editor_document_selection_v1(plainroot_editor_document *document, size_t anchor, size_t cursor);
PLAINROOT_EDITOR_DOCUMENT_API int plainroot_editor_document_history_v1(plainroot_editor_document *document, int redo, size_t *anchor, size_t *cursor);

#ifdef __cplusplus
}
#endif
#endif
