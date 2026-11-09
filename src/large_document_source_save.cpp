#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"
#include "large_document_source_internal.hpp"
#include "large_document_profile.hpp"

#include <plainroot/core/filesystem_atomic_writer.hpp>

#include <array>
#include <filesystem>
#include <utility>

namespace plainroot::editor::prototype {
namespace {

plainroot_core_stream_result_v1 observe_file_version(
    std::string_view path, bool *exists,
    plainroot::core::stream::FileVersion *version,
    std::int32_t *native_error) {
  if (exists == nullptr || version == nullptr)
    return PLAINROOT_CORE_STREAM_INVALID_ARGUMENT;

  plainroot::core::stream::Reader reader;
  const auto opened = plainroot::core::stream::Reader::open_file(
      path, reader, native_error);
  if (opened == PLAINROOT_CORE_STREAM_NOT_FOUND) {
    *exists = false;
    *version = {};
    return opened;
  }
  if (opened != PLAINROOT_CORE_STREAM_OK) return opened;

  *exists = true;
  return reader.file_version(*version, native_error);
}

std::string normalized_path(std::string_view path) {
  std::error_code error;
  const auto absolute = std::filesystem::absolute(
      std::filesystem::path(path), error);
  return error ? std::string(path) : absolute.lexically_normal().string();
}

}  // namespace

RequestStatus LargeDocumentSource::request_save_as(
    std::string_view path, std::uint64_t expected_revision,
    bool allow_overwrite, std::uint64_t *request_id) {
  if (request_id != nullptr) *request_id = 0;
  if (request_id == nullptr || path.empty() ||
      path.find('\0') != std::string_view::npos)
    return RequestStatus::invalid_argument;

  Request request;
  request.kind = Request::Kind::save_as;
  request.document_revision = expected_revision;
  request.allow_overwrite = allow_overwrite;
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
  plainroot::core::stream::FileVersion current_source_version;
  if (!file_version_known_ ||
      reader_.file_version(current_source_version) !=
          PLAINROOT_CORE_STREAM_OK ||
      current_source_version != original_file_version_) {
    completion->source_changed = true;
    completion->save_result = PLAINROOT_CORE_FS_BUSY;
    return SourceError::source_changed;
  }

  bool target_exists = false;
  plainroot::core::stream::FileVersion target_version;
  const auto target_open = observe_file_version(
      request.save_path, &target_exists, &target_version,
      &completion->native_error);
  if (target_open != PLAINROOT_CORE_STREAM_OK &&
      target_open != PLAINROOT_CORE_STREAM_NOT_FOUND) {
    completion->save_result =
        target_open == PLAINROOT_CORE_STREAM_NOT_SUPPORTED
            ? PLAINROOT_CORE_FS_NOT_SUPPORTED
            : PLAINROOT_CORE_FS_IO_ERROR;
    return detail::map_stream_error(target_open);
  }

  const bool same_saved_path = normalized_path(request.save_path) ==
                               normalized_path(saved_path_);
  const bool target_changed = same_saved_path
      ? !target_exists || !saved_file_version_known_ ||
            target_version != saved_file_version_
      : target_exists;
  if (target_changed && !request.allow_overwrite) {
    completion->save_conflict = true;
    completion->save_result = PLAINROOT_CORE_FS_BUSY;
    return SourceError::none;
  }

  fs::AtomicWriter writer;
  fs::WriteOptions options{};
  options.flags = PLAINROOT_CORE_FS_WRITE_PRESERVE_PERMISSIONS;
  if (!target_exists && !request.allow_overwrite)
    options.flags |= PLAINROOT_CORE_FS_WRITE_NO_REPLACE;
  std::int32_t native_error = 0;
  const bool profile_save_io = large_document_profile_enabled() ||
                               large_document_profile_line_windows();
  const auto stream_started = LargeDocumentProfileClock::now();
  auto result = writer.open(request.save_path, options, &native_error);
  if (result != PLAINROOT_CORE_FS_OK) {
    if (result == PLAINROOT_CORE_FS_ALREADY_EXISTS && !target_exists &&
        !request.allow_overwrite) {
      completion->save_conflict = true;
      completion->save_result = PLAINROOT_CORE_FS_BUSY;
      completion->native_error = native_error;
      return SourceError::none;
    }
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
      if (read_error == SourceError::source_changed) {
        completion->source_changed = true;
        completion->save_result = PLAINROOT_CORE_FS_BUSY;
        return read_error;
      }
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
  if (profile_save_io)
    log_large_document_profile("save-stream", stream_started, 0,
                               editable_->size_bytes());

  // The target and opened source may change while a large document is being
  // streamed to the temporary file. Recheck both at the end of the write so
  // we do not commit a snapshot after an intervening external edit. A small
  // compare-to-rename race remains because POSIX rename has no conditional
  // replace operation keyed to this file version.
  const auto validation_started = LargeDocumentProfileClock::now();
  plainroot::core::stream::FileVersion latest_source_version;
  if (reader_.file_version(latest_source_version,
                           &completion->native_error) !=
          PLAINROOT_CORE_STREAM_OK ||
      latest_source_version != original_file_version_) {
    completion->source_changed = true;
    completion->save_result = PLAINROOT_CORE_FS_BUSY;
    return SourceError::source_changed;
  }

  bool latest_target_exists = false;
  plainroot::core::stream::FileVersion latest_target_version;
  const auto latest_target_open = observe_file_version(
      request.save_path, &latest_target_exists, &latest_target_version,
      &completion->native_error);
  if (latest_target_open != PLAINROOT_CORE_STREAM_OK &&
      latest_target_open != PLAINROOT_CORE_STREAM_NOT_FOUND) {
    completion->save_result =
        latest_target_open == PLAINROOT_CORE_STREAM_NOT_SUPPORTED
            ? PLAINROOT_CORE_FS_NOT_SUPPORTED
            : PLAINROOT_CORE_FS_IO_ERROR;
    return detail::map_stream_error(latest_target_open);
  }
  const bool target_still_matches =
      latest_target_exists == target_exists &&
      (!target_exists || latest_target_version == target_version);
  if (!target_still_matches) {
    completion->save_conflict = true;
    completion->save_result = PLAINROOT_CORE_FS_BUSY;
    return SourceError::none;
  }

  if (!editable_->prepare_checkpoint()) {
    completion->save_result = PLAINROOT_CORE_FS_OUT_OF_MEMORY;
    return SourceError::out_of_memory;
  }

  if (profile_save_io)
    log_large_document_profile("save-revalidate", validation_started, 0,
                               editable_->size_bytes());
  const auto commit_started = LargeDocumentProfileClock::now();
  result = writer.commit(&native_error);
  if (profile_save_io)
    log_large_document_profile(
        "save-commit", commit_started, 0, editable_->size_bytes(),
        result == PLAINROOT_CORE_FS_OK ||
            result == PLAINROOT_CORE_FS_COMMITTED_NOT_DURABLE);
  if (result == PLAINROOT_CORE_FS_ALREADY_EXISTS && !target_exists &&
      !request.allow_overwrite) {
    completion->save_conflict = true;
    completion->save_result = PLAINROOT_CORE_FS_BUSY;
    completion->native_error = native_error;
    return SourceError::none;
  }
  completion->save_result = result;
  completion->native_error = native_error;
  completion->save_committed =
      result == PLAINROOT_CORE_FS_OK ||
      result == PLAINROOT_CORE_FS_COMMITTED_NOT_DURABLE;
  if (completion->save_committed) {
    editable_->commit_checkpoint();
    saved_path_ = request.save_path;
    // Atomic replacement changes the old inode's ctime when its final
    // pathname is removed. The reader intentionally stays attached to that
    // inode because untouched piece-table ranges still refer to it, so move
    // its comparison baseline forward after our own successful save.
    plainroot::core::stream::FileVersion current_source_version;
    file_version_known_ =
        reader_.file_version(current_source_version, nullptr) ==
        PLAINROOT_CORE_STREAM_OK;
    if (file_version_known_)
      original_file_version_ = current_source_version;

    plainroot::core::stream::Reader committed_reader;
    saved_file_version_known_ =
        plainroot::core::stream::Reader::open_file(
            saved_path_, committed_reader, nullptr) ==
            PLAINROOT_CORE_STREAM_OK &&
        committed_reader.file_version(saved_file_version_, nullptr) ==
            PLAINROOT_CORE_STREAM_OK;
    return SourceError::none;
  }
  editable_->discard_checkpoint();
  return result == PLAINROOT_CORE_FS_OUT_OF_MEMORY
             ? SourceError::out_of_memory
             : SourceError::io_error;
}

}  // namespace plainroot::editor::prototype
