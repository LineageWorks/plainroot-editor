#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"
#include "large_document_source_internal.hpp"

#include <plainroot/core/filesystem_atomic_writer.hpp>

#include <array>
#include <utility>

namespace plainroot::editor::prototype {

RequestStatus LargeDocumentSource::request_save_as(
    std::string_view path, std::uint64_t expected_revision,
    std::uint64_t *request_id) {
  if (request_id != nullptr) *request_id = 0;
  if (request_id == nullptr || path.empty() ||
      path.find('\0') != std::string_view::npos)
    return RequestStatus::invalid_argument;

  Request request;
  request.kind = Request::Kind::save_as;
  request.document_revision = expected_revision;
  try {
    request.save_path.assign(path);
  } catch (...) {
    return RequestStatus::out_of_memory;
  }
  return queue_request(std::move(request), request_id);
}

SourceError LargeDocumentSource::save_snapshot(
    const Request &request, ViewCompletion *completion) {
  if (editable_ == nullptr || completion == nullptr)
    return SourceError::io_error;
  if (request.document_revision != document_revision_)
    return SourceError::stale_revision;

  namespace fs = plainroot::core::filesystem;
  fs::AtomicWriter writer;
  fs::WriteOptions options{};
  options.flags = PLAINROOT_CORE_FS_WRITE_PRESERVE_PERMISSIONS;
  std::int32_t native_error = 0;
  auto result = writer.open(request.save_path, options, &native_error);
  if (result != PLAINROOT_CORE_FS_OK) {
    completion->save_result = result;
    completion->native_error = native_error;
    return result == PLAINROOT_CORE_FS_OUT_OF_MEMORY
               ? SourceError::out_of_memory
               : SourceError::io_error;
  }

  if (original_byte_offset_ != 0) {
    std::size_t written = 0;
    result = writer.write(std::string_view("\xef\xbb\xbf", 3), &written,
                          &native_error);
    if (result != PLAINROOT_CORE_FS_OK || written != 3) {
      completion->save_result = result == PLAINROOT_CORE_FS_OK
                                    ? PLAINROOT_CORE_FS_IO_ERROR
                                    : result;
      completion->native_error = native_error;
      return result == PLAINROOT_CORE_FS_OUT_OF_MEMORY
                 ? SourceError::out_of_memory
                 : SourceError::io_error;
    }
  }

  std::array<char, detail::kScanChunkBytes> chunk{};
  std::uint64_t offset = 0;
  while (offset < editable_->size_bytes()) {
    std::size_t bytes_read = 0;
    const SourceError read_error = editable_->read(
        offset, chunk, &bytes_read, &native_error);
    if (read_error != SourceError::none || bytes_read == 0) {
      completion->save_result =
          read_error == SourceError::out_of_memory
              ? PLAINROOT_CORE_FS_OUT_OF_MEMORY
              : PLAINROOT_CORE_FS_IO_ERROR;
      completion->native_error = native_error;
      return read_error == SourceError::out_of_memory
                 ? read_error
                 : SourceError::io_error;
    }

    std::size_t bytes_written = 0;
    result = writer.write(std::string_view(chunk.data(), bytes_read),
                          &bytes_written, &native_error);
    if (result != PLAINROOT_CORE_FS_OK || bytes_written != bytes_read) {
      completion->save_result = result == PLAINROOT_CORE_FS_OK
                                    ? PLAINROOT_CORE_FS_IO_ERROR
                                    : result;
      completion->native_error = native_error;
      return result == PLAINROOT_CORE_FS_OUT_OF_MEMORY
                 ? SourceError::out_of_memory
                 : SourceError::io_error;
    }
    offset += bytes_read;
  }

  result = writer.commit(&native_error);
  completion->save_result = result;
  completion->native_error = native_error;
  completion->save_committed =
      result == PLAINROOT_CORE_FS_OK ||
      result == PLAINROOT_CORE_FS_COMMITTED_NOT_DURABLE;
  if (completion->save_committed) return SourceError::none;
  return result == PLAINROOT_CORE_FS_OUT_OF_MEMORY
             ? SourceError::out_of_memory
             : SourceError::io_error;
}

}  // namespace plainroot::editor::prototype
